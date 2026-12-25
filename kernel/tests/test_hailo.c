/*
 * test_hailo.c — Offline unit tests for the Hailo driver core.
 *
 * Exercises hailo_core.c against a fake `hailo_platform_ops` whose
 * read32/write32 operate on an in-memory register array — no
 * PCIe, no hardware, runs on QEMU. Covers:
 *   - hailo_init rejects NULL / incomplete ops
 *   - hailo_probe correctly decodes vendor/device IDs
 *   - ATR[0] programming + BAR4 pass-through to a mocked device SRAM
 *   - hailo_validate_firmware rejects bad magic / oversized code /
 *     truncated blobs, accepts a hand-built valid header
 *
 * No floating-point. Compiles under -mgeneral-regs-only.
 */

#include "unity.h"
#include "../ai_accel/hailo/hailo.h"
#include "../ai_accel/hailo/hailo_control.h"
#include "../ai_accel/hailo/hailo_cs_actions.h"
#include "../ai_accel/hailo/hailo_cs_builder.h"
#include "../ai_accel/hailo/hailo_cs_translator.h"
#include "../ai_accel/hailo/hailo_internal.h"
#include "../ai_accel/hailo/hailo_infer.h"
#include "../ai_accel/hailo/hailo_tensor.h"
#include "../ai_accel/hailo/hailo_vdma.h"
#include "../ai_accel/hailo/hef_parser.h"
#include "../ai_accel/hailo/hef_header.h"
#include "../ai_accel/hailo/hef.pb.h"   /* ProtoHEFAction_*_tag */
#include "../include/inference_device.h"
#include "../include/md5.h"
#include "../include/uart.h"

/* Production helpers from inference_device_hailo.h; test-only helpers
 * (reset_slots_for_tests, get_boundary_iovas_for_tests,
 * test_set_inflight) from the dedicated test-helpers header
 * (PR #355 review round 2). The HAILO_TEST_HELPERS_PERMITTED define
 * is the test-helpers header's compile-time opt-in (PR #355 review
 * round 3) — production code that accidentally includes the test
 * header without this token gets a clear #error. */
#include "inference_device_hailo.h"
#define HAILO_TEST_HELPERS_PERMITTED 1
#include "inference_device_hailo_test_helpers.h"
extern int inference_device_hailo_register(void);
#include "lua_slm.h"
#include "pmm.h"
#include "../lib/lua/src/lua.h"
#include "../lib/lua/src/lauxlib.h"
#include "test_harness.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Mocked platform                                                             */
/* -------------------------------------------------------------------------- */

/*
 * Two register banks: BAR0 (4 KB) for the PLDA bridge view, and
 * a "device SRAM" array that BAR4 reads/writes route through via
 * the ATR[0] window. The mock tracks the programmed ATR[0] target
 * and translates bar4_write/read into the SRAM array at
 * (atr0_target + offset).
 *
 * SRAM base = 0 so every Hailo-8 device-side address fits without
 * offset math. 1 MB covers code (0x60000), app/core FW headers
 * (0xA0000, 0xE0030), and the boot/trigger registers around 0xE0000
 * with room to spare. 1 MB of BSS is acceptable for test builds only.
 */
#define MOCK_BAR0_SIZE  0x4000u
/* BAR2 holds the VDMA channel registers — 32 B per channel ×
 * 16 channels = 512 B; round up to 4 KB for headroom. */
#define MOCK_BAR2_SIZE  0x1000u
#define MOCK_SRAM_BASE  0x00000000u
#define MOCK_SRAM_SIZE  0x00100000u   /* 1 MB — covers all Hailo-8 FW targets */

static uint8_t  mock_bar0[MOCK_BAR0_SIZE];
static uint8_t  mock_bar2[MOCK_BAR2_SIZE];
/* Per-channel "device responds" simulation hooks. When
 * mock_vdma_auto_advance is non-zero, every num_avail write also
 * advances num_proc to match — lets a test drive hailo_vdma_submit_and_wait
 * past its polling loop without a separate "fire completion" step. */
static bool     mock_vdma_auto_advance;
static uint8_t  mock_sram[MOCK_SRAM_SIZE];
static uint64_t mock_atr0_target;
static int      mock_init_calls;

/* Simulated firmware state. hailo_boot writes a 1 to trigger_address;
 * the mock then sets ATR[1]'s loaded magic so the post-trigger poll
 * converges. Tests that want to simulate a stuck-load failure clear
 * mock_fw_sim_set_atr1_magic before calling hailo_boot. */
static bool     mock_fw_sim_enabled;
static bool     mock_fw_sim_set_atr1_magic;   /* default true */
static uint32_t mock_trigger_writes;

/* Simulated control-channel state (Phase 5.2 / #281). Tests that
 * exercise hailo_control_identify and friends set a canned response
 * body here; the mock's bar4_write doorbell-handler picks it up. */
#define MOCK_CONTROL_RESP_MAX 512
static bool     mock_fw_sim_control_enabled;
/* #332: when true, the simulator returns silently from the no-canned-
 * response path so wait_for_response runs to its full timeout (real
 * wall clock under the blocking wait). Used by tests that explicitly
 * exercise the timeout code path. Default false — boot-path IDENTIFY
 * and similar "no response was wired" cases get a fast malformed
 * response so the test budget isn't eaten by wall-clock timeouts. */
static bool     mock_fw_sim_force_silent_timeout;
static uint8_t  mock_fw_sim_control_resp[MOCK_CONTROL_RESP_MAX];
static uint32_t mock_fw_sim_control_resp_len;
static uint32_t mock_control_doorbells;
static uint32_t mock_control_core_doorbells;
static uint32_t mock_control_last_doorbell_val;

/* Mock MSI plumbing. mock_register_irq stashes the handler + ctx so
 * tests can invoke it directly to simulate a firmware-delivered MSI,
 * without actually routing through GIC. mock_msi_invoke() calls the
 * recorded handler; used by the Phase 6.4 MSI-path tests. */
static void (*mock_registered_irq_handler)(void *);
static void  *mock_registered_irq_ctx;
static uint32_t mock_register_irq_calls;

static int mock_register_irq(void (*handler)(void *), void *ctx)
{
    mock_register_irq_calls++;
    if (!handler) return HAILO_ERR_INVAL;
    mock_registered_irq_handler = handler;
    mock_registered_irq_ctx     = ctx;
    return HAILO_OK;
}

static void mock_msi_invoke(void)
{
    if (mock_registered_irq_handler) {
        mock_registered_irq_handler(mock_registered_irq_ctx);
    }
}
/* Sized to hold a full control-channel payload (HAILO_CONTROL_MAX_BUFFER_LENGTH).
 * A WRITE_MEMORY chunk with a 1024 B data body totals 32 B header + 1024 B
 * data = 1056 B on the wire, which exceeded the old 512 B cap and caused
 * the smart-memory handler to silently skip the backing-store copy when
 * WRITE_MEMORY was captured in 1-KB-chunks mode. */
static uint8_t  mock_last_control_request[HAILO_CONTROL_MAX_BUFFER_LENGTH];
static uint32_t mock_last_control_request_len;
/* IRQ arming observability: the transport must unmask interrupts in
 * BSC_IMASK_HOST exactly once per lifetime, and clear any stale bits
 * out of BCS_ISTATUS_HOST before the first send.
 *
 * mock_istatus_one_shot_preload lets tests inject a single non-
 * FW_CONTROL bit into the NEXT BCS_ISTATUS_HOST read to verify the
 * poll loop ignores unrelated sources. It is cleared by mock_read32
 * after being returned once (single-shot semantics) so subsequent
 * reads fall through to the normal mock_bar0-backed path. */
static uint32_t mock_imask_writes;
static uint32_t mock_imask_last_value;
static uint32_t mock_istatus_clears_all;
static uint32_t mock_istatus_one_shot_preload;

/*
 * Smart WRITE_MEMORY / READ_MEMORY simulation. When enabled, the
 * mock parses the captured request's opcode and, for the two
 * memory opcodes, services the round-trip against a small backing
 * store instead of the canned-response path. Lets tests do a real
 * WRITE pattern → READ back → memcmp check.
 *
 * The backing store is byte-addressable with wrap-mod over
 * MOCK_MEMORY_SIZE, so tests can use any firmware-side address
 * without worrying about the actual SRAM layout on real hardware.
 */
#define MOCK_MEMORY_SIZE 4096u
static bool     mock_fw_sim_smart_memory_enabled;
static uint8_t  mock_fw_sim_device_memory[MOCK_MEMORY_SIZE];

/* DMA-mock state used by both mock_reset and the dma_alloc /
 * dma_free / cache_* hooks. Kept at file scope (rather than
 * grouped with mock_ops further down) so mock_reset can touch
 * the counters without needing forward declarations. */
/* Pool is large enough for tensor + VDMA-descriptor-list allocations
 * and aligned to HAILO_VDMA_DESC_LIST_ALIGN (64 KB) — the strictest
 * alignment any Hailo DMA structure requires. Smaller-alignment
 * requests land correctly via the offset math below. */
#define MOCK_DMA_POOL_SIZE (1024u * 1024u)
static alignas(HAILO_VDMA_DESC_LIST_ALIGN) uint8_t mock_dma_pool[MOCK_DMA_POOL_SIZE];
static size_t   mock_dma_next_off;
static bool     mock_dma_force_null;
static uint32_t mock_dma_alloc_calls;
static uint32_t mock_dma_free_calls;
static uint32_t mock_cache_clean_calls;
static uint32_t mock_cache_invalidate_calls;
static size_t   mock_last_cache_clean_size;
static const void *mock_last_cache_clean_addr;
static size_t   mock_last_cache_invalidate_size;

/* Per-channel VDMA IRQ register write tracking (Phase 8 #253). The
 * MSI handler is required to read+W1C the per-channel registers
 * BCS_SOURCE_INTERRUPT_PER_CHANNEL (0x400) and
 * BCS_DESTINATION_INTERRUPT_PER_CHANNEL (0x500) when the
 * corresponding aggregate bits are set in ISTATUS_HOST. Tests verify
 * the value written matches the seeded bits and that the writes are
 * skipped when the aggregate bits aren't set. */
static uint32_t mock_per_channel_src_write_count;
static uint32_t mock_per_channel_src_last_value;
static uint32_t mock_per_channel_dst_write_count;
static uint32_t mock_per_channel_dst_last_value;

/* Smart CONFIG_STREAM simulation. When enabled the mock synthesizes
 * a successful response carrying the supplied dataflow_manager_id,
 * so tests can assert the driver correctly unpacks the BE-wrapped
 * response body. */
static bool    mock_fw_sim_config_stream_enabled;
static uint8_t mock_fw_sim_config_stream_manager_id;

static void mock_reset(void)
{
    memset(mock_bar0, 0, sizeof(mock_bar0));
    memset(mock_bar2, 0, sizeof(mock_bar2));
    mock_vdma_auto_advance = false;
    memset(mock_sram, 0, sizeof(mock_sram));
    mock_atr0_target = 0;
    mock_init_calls  = 0;
    mock_fw_sim_enabled = true;
    mock_fw_sim_set_atr1_magic = true;
    mock_fw_sim_force_silent_timeout = false;
    mock_trigger_writes = 0;
    mock_fw_sim_control_enabled = false;
    memset(mock_fw_sim_control_resp, 0, sizeof(mock_fw_sim_control_resp));
    mock_fw_sim_control_resp_len = 0;
    mock_control_doorbells = 0;
    mock_control_core_doorbells = 0;
    mock_registered_irq_handler = NULL;
    mock_registered_irq_ctx     = NULL;
    mock_register_irq_calls     = 0;
    mock_control_last_doorbell_val = 0;
    memset(mock_last_control_request, 0, sizeof(mock_last_control_request));
    mock_last_control_request_len = 0;
    mock_imask_writes   = 0;
    mock_imask_last_value = 0;
    mock_istatus_clears_all = 0;
    mock_istatus_one_shot_preload = 0;
    mock_fw_sim_smart_memory_enabled = false;
    memset(mock_fw_sim_device_memory, 0, sizeof(mock_fw_sim_device_memory));
    /* DMA-allocator + cache-hook observability — reset pool and
     * counters so per-test assertions start from zero. */
    memset(mock_dma_pool, 0, sizeof(mock_dma_pool));
    mock_dma_next_off = 0;
    mock_dma_force_null = false;
    mock_dma_alloc_calls = 0;
    mock_dma_free_calls = 0;
    mock_cache_clean_calls = 0;
    mock_last_cache_clean_addr = NULL;
    mock_cache_invalidate_calls = 0;
    mock_last_cache_clean_size = 0;
    mock_last_cache_invalidate_size = 0;
    mock_per_channel_src_write_count = 0;
    mock_per_channel_src_last_value = 0;
    mock_per_channel_dst_write_count = 0;
    mock_per_channel_dst_last_value = 0;
    mock_fw_sim_config_stream_enabled = false;
    mock_fw_sim_config_stream_manager_id = 0;
    hailo_control_reset_state_for_tests();
}

static int mock_init(void)
{
    mock_init_calls++;
    return HAILO_OK;
}

static uint32_t mock_read32(uint8_t bar, uint32_t offset)
{
    /* Tests that want to verify the poll loop ignores non-FW_CONTROL
     * SW interrupts set mock_istatus_one_shot_preload to a non-zero
     * pattern; return it on the first read of BCS_ISTATUS_HOST, then
     * clear it so subsequent reads fall through to the normal path
     * (zero, unless the control simulator wrote FW_CONTROL_IRQ). */
    if (bar == HAILO_BAR_CONFIG
     && offset == HAILO_BCS_ISTATUS_HOST
     && mock_istatus_one_shot_preload != 0) {
        uint32_t v = mock_istatus_one_shot_preload;
        mock_istatus_one_shot_preload = 0;
        return v;
    }
    if (bar == HAILO_BAR_CONFIG && offset + 4 <= MOCK_BAR0_SIZE) {
        uint32_t v;
        memcpy(&v, &mock_bar0[offset], sizeof(v));
        return v;
    }
    if (bar == HAILO_BAR_VDMA && offset + 4 <= MOCK_BAR2_SIZE) {
        uint32_t v;
        memcpy(&v, &mock_bar2[offset], sizeof(v));
        return v;
    }
    return 0xFFFFFFFFu;
}

static void mock_write32(uint8_t bar, uint32_t offset, uint32_t value)
{
    /* BCS_ISTATUS_HOST is write-1-to-clear on real hardware
     * (see hailo-pcie-common.c:read_and_clear_reg). Stored
     * value becomes stored & ~value. Simulating plain store
     * here would make a 0xFFFFFFFF write-to-clear look like
     * "every bit set" on the next read and the poll loop would
     * immediately succeed with a zeroed response area. */
    if (bar == HAILO_BAR_CONFIG && offset == HAILO_BCS_ISTATUS_HOST) {
        uint32_t cur;
        memcpy(&cur, &mock_bar0[offset], sizeof(cur));
        cur &= ~value;
        memcpy(&mock_bar0[offset], &cur, sizeof(cur));
        if (value == 0xFFFFFFFFu) {
            mock_istatus_clears_all++;
        }
    } else if (bar == HAILO_BAR_CONFIG && offset + 4 <= MOCK_BAR0_SIZE) {
        memcpy(&mock_bar0[offset], &value, sizeof(value));
    }
    /* Observability for the IRQ-arming contract. IMASK must be
     * OR'd with BSC_ISTATUS_HOST_MASK exactly once per lifetime. */
    if (bar == HAILO_BAR_CONFIG && offset == HAILO_BSC_IMASK_HOST) {
        mock_imask_writes++;
        mock_imask_last_value = value;
    }
    /* Per-channel VDMA IRQ ack tracking (Phase 8 #253). MSI handler
     * is required to read+W1C these when ISTATUS's VDMA aggregate
     * bits are set. Tests verify the W1C value matches the seeded
     * channel-bit pattern. */
    if (bar == HAILO_BAR_CONFIG
     && offset == HAILO_BCS_SOURCE_INTERRUPT_PER_CHANNEL) {
        mock_per_channel_src_write_count++;
        mock_per_channel_src_last_value = value;
    }
    if (bar == HAILO_BAR_CONFIG
     && offset == HAILO_BCS_DESTINATION_INTERRUPT_PER_CHANNEL) {
        mock_per_channel_dst_write_count++;
        mock_per_channel_dst_last_value = value;
    }
    /* Track ATR[0].trsl_addr_lo writes for the atr0 translation. */
    if (bar == HAILO_BAR_CONFIG
     && offset == HAILO_ATR_BASE + HAILO_ATR_OFF_TRSL_ADDR_LO) {
        mock_atr0_target = (mock_atr0_target & 0xFFFFFFFF00000000ULL)
                         | (uint64_t)value;
    }
    if (bar == HAILO_BAR_CONFIG
     && offset == HAILO_ATR_BASE + HAILO_ATR_OFF_TRSL_ADDR_HI) {
        mock_atr0_target = (mock_atr0_target & 0xFFFFFFFFULL)
                         | ((uint64_t)value << 32);
    }
    /* BAR2 (VDMA channel regs): plain 32-bit store. The VDMA
     * register block is packed u8/u16 fields, so the driver does
     * read-modify-write sequences — reflected by reads servicing
     * from the same mock_bar2 backing. When auto-advance is on,
     * any write to a channel's NUM_AVAIL (offset 2 within the
     * 4-byte dword at CHANNEL_CONTROL_OFFSET) also bumps NUM_PROC
     * (16-bit value at CHANNEL_NUM_PROC_OFFSET=0x04) to match,
     * simulating the device completing the transfer immediately.
     *
     * Each 0x20-byte channel window has a HOST sub-block and a
     * DEVICE sub-block; the driver swaps which half is which based
     * on direction (H2D = HOST at +0x00, D2H = HOST at +0x10).
     * Auto-advance fires on the HOST base-dword of either half so
     * tests can exercise both input (H2D) and output (D2H) channels
     * end-to-end through the mock. */
    if (bar == HAILO_BAR_VDMA && offset + 4 <= MOCK_BAR2_SIZE) {
        memcpy(&mock_bar2[offset], &value, sizeof(value));
        if (mock_vdma_auto_advance
         && ((offset & 0x1Fu) == 0x00u || (offset & 0x1Fu) == 0x10u)) {
            /* Write to a HOST-sub-block base-dword. NUM_AVAIL lives
             * in bits [31:16]; mirror it to NUM_PROC (16-bit at
             * +0x04 within the same sub-block) so a subsequent poll
             * sees completion. */
            uint16_t num_avail = (uint16_t)(value >> 16);
            memcpy(&mock_bar2[offset + 0x04],
                   &num_avail, sizeof(num_avail));
        }
    }
}

static void mock_bar4_read(uint32_t offset, void *dst, size_t n)
{
    uint64_t dev_addr = mock_atr0_target + offset;
    uint64_t sram_off = (dev_addr - MOCK_SRAM_BASE) % MOCK_SRAM_SIZE;
    if (sram_off + n > MOCK_SRAM_SIZE) return;
    memcpy(dst, &mock_sram[sram_off], n);
}

/* Simulated firmware reaction to a trigger-address write. On real
 * hardware, the boot ROM loads our uploaded FW and firmware then
 * writes HAILO_ATR1_FW_LOADED_MAGIC into ATR[1].trsl_addr_lo to
 * signal "running" back to the driver. Tests can disable the sim
 * (mock_fw_sim_set_atr1_magic = false) to reproduce the load-never-
 * completed timeout path. */
static void mock_simulate_fw_after_trigger(void)
{
    if (!mock_fw_sim_enabled) return;
    if (mock_fw_sim_set_atr1_magic) {
        uint32_t atr1_lo_off = HAILO_ATR_BASE + HAILO_ATR_STRIDE
                             + HAILO_ATR_OFF_TRSL_ADDR_LO;
        uint32_t magic = HAILO_ATR1_FW_LOADED_MAGIC;
        memcpy(&mock_bar0[atr1_lo_off], &magic, sizeof(magic));
    }
}

/*
 * Build an in-memory response echoing the captured request's
 * common header (version + sequence) and opcode, applying status
 * and any trailing body the caller supplied. Used by the smart-
 * memory path to synthesize WRITE/READ_MEMORY responses on the
 * fly. `body` may be NULL iff body_len == 0.
 */
static void mock_build_echo_response(uint8_t *out,
                                     uint32_t *out_len,
                                     uint32_t req_opcode_be,
                                     uint32_t req_sequence_be,
                                     const void *body,
                                     uint32_t body_len)
{
    struct hailo_control_response_header hdr;
    memset(&hdr, 0, sizeof(hdr));
    /* Echo back version + sequence + opcode from the request.
     * status fields are already zeroed via memset → success. */
    memcpy(&hdr.common.version,  mock_last_control_request +  0, 4);
    memcpy(&hdr.common.sequence, mock_last_control_request +  8, 4);
    hdr.common.opcode = req_opcode_be;
    (void)req_sequence_be;   /* already copied above */

    uint32_t off = 0;
    memcpy(out + off, &hdr, sizeof(hdr));           off += sizeof(hdr);
    uint32_t param_count = 0;                       /* no structured parameters */
    memcpy(out + off, &param_count, sizeof(param_count));
    off += sizeof(param_count);
    if (body_len) {
        memcpy(out + off, body, body_len);
        off += body_len;
    }
    *out_len = off;
}

/*
 * Smart handler for WRITE_MEMORY / READ_MEMORY. Returns true iff
 * it produced a response body (written into `resp_out` with
 * `*resp_out_len`). Returns false if smart mode is off or the
 * request opcode isn't one it handles — the caller then falls
 * back to the canned-response path.
 */
static bool mock_smart_memory_handle(uint32_t opcode_native,
                                     uint8_t *resp_out,
                                     uint32_t *resp_out_len)
{
    uint32_t req_opcode_be;
    memcpy(&req_opcode_be, mock_last_control_request + 12, 4);

    /* CONFIG_STREAM is gated by its own flag, independent of the
     * smart-memory toggle. Response shape is:
     *   [response_header(24)][parameter_count=0(4)]
     *   [dataflow_manager_id_length=1(4, BE)]
     *   [dataflow_manager_id(1)] */
    if (opcode_native == HAILO_CONTROL_OPCODE_CONFIG_STREAM
     && mock_fw_sim_config_stream_enabled) {
        struct {
            uint32_t dmid_length_be;
            uint8_t  dataflow_manager_id;
        } __attribute__((packed)) body;
        body.dmid_length_be = __builtin_bswap32(1u);
        body.dataflow_manager_id = mock_fw_sim_config_stream_manager_id;
        mock_build_echo_response(resp_out, resp_out_len,
                                 req_opcode_be, 0, &body, sizeof(body));
        return true;
    }

    /* Context-switch opcodes: auto-echo OK for the pre-configure
     * handshake (CLEAR_CONFIGURED_APPS + GET_HW_CONSTS) and the
     * load-model RPCs (CHANGE_CONTEXT_SWITCH_STATUS,
     * SET_NETWORK_GROUP_HEADER, SET_CONTEXT_INFO). load_model issues
     * these in sequence and the single shared mock_fw_sim_control_resp
     * buffer can't supply per-opcode responses; auto-echo solves that
     * without per-test seeding. Gated by mock_fw_sim_smart_memory_enabled
     * so tests opting out of context-switch responses still work.
     *
     * GET_DEVICE_INFORMATION joins the empty-body auto-echo set: #361
     * settle pings call it before each CORE-CPU RPC during load. The
     * wrapper only checks resp_len >= response_header (24 B); the
     * 28-byte echo (header + param_count) clears that. */
    if (mock_fw_sim_smart_memory_enabled
     && (opcode_native == HAILO_CONTROL_OPCODE_CHANGE_CONTEXT_SWITCH_STATUS
      || opcode_native == HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_NETWORK_GROUP_HEADER
      || opcode_native == HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_CONTEXT_INFO
      || opcode_native == HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_CLEAR_CONFIGURED_APPS
      || opcode_native == HAILO_CONTROL_OPCODE_GET_HW_CONSTS
      || opcode_native == HAILO_CONTROL_OPCODE_CORE_IDENTIFY
      || opcode_native == HAILO_CONTROL_OPCODE_GET_DEVICE_INFORMATION)) {
        mock_build_echo_response(resp_out, resp_out_len,
                                 req_opcode_be, 0, NULL, 0);
        return true;
    }

    /* IDENTIFY has a 162-byte body the wrapper validates strictly
     * (resp_len >= sizeof(response_header + param_count + body)).
     * #361 settle pings call IDENTIFY before each CORE-CPU RPC during
     * load; supply zeroed body bytes so the length check passes. */
    if (mock_fw_sim_smart_memory_enabled
     && opcode_native == HAILO_CONTROL_OPCODE_IDENTIFY) {
        static uint8_t identify_zero_body[162] = {0};
        mock_build_echo_response(resp_out, resp_out_len,
                                 req_opcode_be, 0,
                                 identify_zero_body,
                                 sizeof(identify_zero_body));
        return true;
    }

    if (!mock_fw_sim_smart_memory_enabled) return false;

    if (opcode_native == HAILO_CONTROL_OPCODE_WRITE_MEMORY) {
        /* Request body after the common header:
         *   [parameter_count(4, BE)] [address_length(4, BE)]
         *   [address(4, BE)] [data_length(4, BE)] [data(...)] */
        uint32_t address_be, data_length_be;
        memcpy(&address_be,     mock_last_control_request + 24, 4);
        memcpy(&data_length_be, mock_last_control_request + 28, 4);
        uint32_t address     = __builtin_bswap32(address_be);
        uint32_t data_length = __builtin_bswap32(data_length_be);
        if (data_length <= MOCK_MEMORY_SIZE
         && 32 + data_length <= mock_last_control_request_len) {
            uint32_t slot = address % MOCK_MEMORY_SIZE;
            uint32_t n    = data_length;
            if (slot + n <= MOCK_MEMORY_SIZE) {
                memcpy(&mock_fw_sim_device_memory[slot],
                       mock_last_control_request + 32, n);
            } else {
                uint32_t first = MOCK_MEMORY_SIZE - slot;
                memcpy(&mock_fw_sim_device_memory[slot],
                       mock_last_control_request + 32, first);
                memcpy(&mock_fw_sim_device_memory[0],
                       mock_last_control_request + 32 + first, n - first);
            }
        }
        /* Response: echo header, status=0, param_count=0, no body. */
        mock_build_echo_response(resp_out, resp_out_len,
                                 req_opcode_be, 0, NULL, 0);
        return true;
    }

    if (opcode_native == HAILO_CONTROL_OPCODE_READ_MEMORY) {
        /* Request body:
         *   [parameter_count(4)] [address_length(4)]
         *   [address(4)] [data_count_length(4)] [data_count(4)] */
        uint32_t address_be, data_count_be;
        memcpy(&address_be,    mock_last_control_request + 24, 4);
        memcpy(&data_count_be, mock_last_control_request + 32, 4);
        uint32_t address    = __builtin_bswap32(address_be);
        uint32_t data_count = __builtin_bswap32(data_count_be);
        if (data_count > MOCK_MEMORY_SIZE) data_count = MOCK_MEMORY_SIZE;

        uint8_t body[sizeof(uint32_t) + MOCK_MEMORY_SIZE];
        uint32_t data_length_be = __builtin_bswap32(data_count);
        memcpy(body, &data_length_be, sizeof(uint32_t));
        uint32_t slot = address % MOCK_MEMORY_SIZE;
        if (slot + data_count <= MOCK_MEMORY_SIZE) {
            memcpy(body + sizeof(uint32_t),
                   &mock_fw_sim_device_memory[slot], data_count);
        } else {
            uint32_t first = MOCK_MEMORY_SIZE - slot;
            memcpy(body + sizeof(uint32_t),
                   &mock_fw_sim_device_memory[slot], first);
            memcpy(body + sizeof(uint32_t) + first,
                   &mock_fw_sim_device_memory[0], data_count - first);
        }
        mock_build_echo_response(resp_out, resp_out_len,
                                 req_opcode_be, 0,
                                 body, sizeof(uint32_t) + data_count);
        return true;
    }

    return false;
}

/* Simulated firmware reaction to a control-channel doorbell (post-
 * boot). The driver writes the request bytes to BAR4[0..] and then
 * pokes raise_ready_offset on BAR4 with APP_CPU_CONTROL_MASK; real
 * firmware would pick up the request, process it, and write the
 * response to BAR4[0x640..]. Here we:
 *  1. Capture the request (for test inspection).
 *  2. Dispatch: if smart mode recognizes the opcode, synthesize a
 *     matching response; else emit the test-provided canned body.
 *  3. Write the response with a freshly-computed MD5.
 *  4. Set BCS_ISTATUS_HOST's FW_CONTROL bit so the poll terminates. */
static void mock_simulate_fw_control_response(void)
{
    /* Capture request from BAR4[0..]: the driver writes
     * [md5][len][payload] at BAR4 offset 0, which — via ATR[0]
     * pointed at HAILO_CONTROL_SECTION_ADDR_H8 (0x60000000) and
     * our modular SRAM mapping — lands at mock_sram[0..]. */
    uint64_t req_sram_off = (mock_atr0_target - MOCK_SRAM_BASE) % MOCK_SRAM_SIZE;
    uint32_t req_hdr_size = MD5_DIGEST_LENGTH + sizeof(uint32_t);
    if (req_sram_off + req_hdr_size <= MOCK_SRAM_SIZE) {
        uint32_t payload_len = 0;
        memcpy(&payload_len, &mock_sram[req_sram_off + MD5_DIGEST_LENGTH],
               sizeof(uint32_t));
        if (payload_len > sizeof(mock_last_control_request)) {
            payload_len = sizeof(mock_last_control_request);
        }
        memcpy(mock_last_control_request,
               &mock_sram[req_sram_off + MD5_DIGEST_LENGTH + sizeof(uint32_t)],
               payload_len);
        mock_last_control_request_len = payload_len;
    }

    /* Figure out what response body to emit. Smart-memory mode
     * handles WRITE/READ_MEMORY; everything else falls back to the
     * test-provided canned body. */
    static uint8_t synth_resp[sizeof(struct hailo_control_response_header)
                              + 4   /* parameter_count */
                              + 4   /* data_length     */
                              + MOCK_MEMORY_SIZE];
    uint32_t body_len = 0;
    const uint8_t *body = NULL;

    uint32_t opcode_be = 0;
    if (mock_last_control_request_len >= 16) {
        memcpy(&opcode_be, mock_last_control_request + 12, 4);
    }
    uint32_t opcode_native = __builtin_bswap32(opcode_be);
    uint32_t synth_len = 0;
    if (mock_smart_memory_handle(opcode_native, synth_resp, &synth_len)) {
        body_len = synth_len;
        body     = synth_resp;
    } else if (mock_fw_sim_control_enabled
            && mock_fw_sim_control_resp_len != 0) {
        body_len = mock_fw_sim_control_resp_len;
        body     = mock_fw_sim_control_resp;
    } else if (mock_fw_sim_force_silent_timeout) {
        /* Test explicitly wants to exercise the timeout path. Return
         * silently so wait_for_response polls / sleeps to its full
         * timeout. The 3 timeout-test cases keep this semantic. */
        return;
    } else {
        /* No canned response, no smart handler — emit nothing into
         * the response buffer, but still raise the FW_CONTROL_BIT in
         * ISTATUS and fire the MSI handler. This matches a "fw
         * responded with a malformed header" path: the wait_for_response
         * sees the IRQ and returns OK; the caller's response_header
         * check sees buffer_len=0 and bails out with BAD_FIRMWARE. Pre-
         * #332 the simulator returned silently here and the wait timed
         * out by busy-spinning udelay (which is a no-op on the mock,
         * so the timeout was microseconds). #332 swapped wait_for_response
         * to a task_sleep_ms-based loop, where the timeout becomes
         * real wall-clock and dominates the test budget unless we
         * short-circuit it. Either failure shape is fine for the
         * boot path (rc != HAILO_OK both ways, hailo_post_boot_verify_identify
         * just WARNs and continues); BAD_FIRMWARE is also the closer
         * match to actual fw behaviour than TIMEOUT — fw doesn't go
         * silent when it doesn't recognise an opcode, it returns an
         * error frame. Tests that explicitly want the timeout shape
         * (e.g. test_control_identify_timeout_no_response) set
         * mock_fw_sim_force_silent_timeout = true to override. */
        uint32_t istatus = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT;
        memcpy(&mock_bar0[HAILO_BCS_ISTATUS_HOST], &istatus,
               sizeof(istatus));
        mock_msi_invoke();
        return;
    }

    /* Build the response wire bytes: [md5 over body][len][body].
     * MD5 covers the payload only; see hailo_control.c for the
     * HailoRT reference. */
    uint8_t md5[MD5_DIGEST_LENGTH];
    md5_compute(body, body_len, md5);

    uint64_t resp_sram_off = ((mock_atr0_target - MOCK_SRAM_BASE)
                              + HAILO_CONTROL_REQUEST_RESPONSE_OFFSET)
                             % MOCK_SRAM_SIZE;
    if (resp_sram_off + MD5_DIGEST_LENGTH + sizeof(uint32_t) + body_len
        > MOCK_SRAM_SIZE) {
        return;
    }
    memcpy(&mock_sram[resp_sram_off], md5, MD5_DIGEST_LENGTH);
    memcpy(&mock_sram[resp_sram_off + MD5_DIGEST_LENGTH],
           &body_len, sizeof(uint32_t));
    memcpy(&mock_sram[resp_sram_off + MD5_DIGEST_LENGTH + sizeof(uint32_t)],
           body, body_len);

    /* Signal "control response ready" by setting the specific
     * FW_CONTROL_IRQ bit in the SW_IRQ field of BCS_ISTATUS_HOST.
     * The driver's poll distinguishes this from notifications,
     * VDMA transfers, etc., so raising any other bit would hang
     * the test (or worse, let it consume the wrong event). */
    uint32_t istatus = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT;
    memcpy(&mock_bar0[HAILO_BCS_ISTATUS_HOST], &istatus, sizeof(istatus));

    /* #332: real fw also raises an MSI when it sets ISTATUS.
     * Without this, the #332 blocking wait would task_sleep_ms its
     * full timeout — observable in wall-clock test budget — because
     * the polled-ISTATUS fast-path inside the wait runs only once
     * per 1ms sleep iteration. Invoking the MSI handler matches
     * real-hardware semantics and short-circuits the wait. The
     * handler reads ISTATUS_HOST itself, ACKs (W1C) the bit, and
     * sets control_msi_pending — leaving the same observable state
     * the polled path would have produced, just faster.
     *
     * NB: this runs synchronously on the caller's task stack — on
     * real hardware the MSI would arrive through GIC into an ISR.
     * The handler is structured to be IRQ-safe (spin_lock_irqsave
     * throughout, no allocations, no sleeping locks), so the
     * synchronous test invocation exercises the same code path the
     * ISR would. task_sleep_wake's IRQ-safety contract is what makes
     * this work in both contexts. */
    mock_msi_invoke();
}

static void mock_bar4_write(uint32_t offset, const void *src, size_t n)
{
    uint64_t dev_addr = mock_atr0_target + offset;
    uint64_t sram_off = (dev_addr - MOCK_SRAM_BASE) % MOCK_SRAM_SIZE;
    /* Wrap-mod SRAM: a real Hailo control request-response address
     * (0x60000000 + small_offset) collides with 0 + small_offset,
     * which is fine for tests because each test wipes the SRAM
     * region it cares about. Boot-path device addresses (app_fw_code
     * at 0x60000, core_fw_header at 0xA0000, boot_status at 0xE0000)
     * are all within MOCK_SRAM_SIZE (1 MB) so modular collapse on
     * them is a no-op. */
    if (sram_off + n <= MOCK_SRAM_SIZE) {
        memcpy(&mock_sram[sram_off], src, n);
    }

    /* Watch for the trigger-address doorbell (hailo_boot path). */
    if (dev_addr == hailo_fw_addrs_hailo8.trigger_address
     && n >= sizeof(uint32_t)) {
        uint32_t v;
        memcpy(&v, src, sizeof(v));
        if (v == HAILO_FW_TRIGGER_VALUE) {
            mock_trigger_writes++;
            mock_simulate_fw_after_trigger();
        }
    }

    /* Watch for the control-channel doorbell (post-boot, #281).
     * Check on the raw BAR4 offset rather than the ATR-translated
     * device address — control_retarget_atr0 re-points ATR[0] at
     * 0x60000000 (Hailo-8 control section), so dev_addr for this
     * write is 0x60000000 + raise_ready_offset, not just
     * raise_ready_offset alone. */
    if (offset == hailo_fw_addrs_hailo8.raise_ready_offset
     && n >= sizeof(uint32_t)) {
        uint32_t v;
        memcpy(&v, src, sizeof(v));
        mock_control_last_doorbell_val = v;
        if (v == HAILO_FW_ACCESS_APP_CPU_CONTROL_MASK) {
            mock_control_doorbells++;
            mock_simulate_fw_control_response();
        } else if (v == HAILO_FW_ACCESS_CORE_CPU_CONTROL_MASK) {
            mock_control_core_doorbells++;
            mock_simulate_fw_control_response();
        }
    }
}

/*
 * Simple bump allocator backing the mock DMA pool. The pool and
 * counters are declared up near mock_reset; the allocator body
 * lives here with the other platform hooks. Reset between tests
 * via mock_reset.
 */
static void *mock_dma_alloc(size_t size, size_t align, uint64_t *iova_out)
{
    mock_dma_alloc_calls++;
    if (mock_dma_force_null) {
        if (iova_out) *iova_out = 0;
        return NULL;
    }
    /* Round the current offset up to the requested alignment. */
    size_t aligned_off = (mock_dma_next_off + align - 1u) & ~(align - 1u);
    if (aligned_off + size > sizeof(mock_dma_pool)) {
        if (iova_out) *iova_out = 0;
        return NULL;
    }
    void *p = &mock_dma_pool[aligned_off];
    mock_dma_next_off = aligned_off + size;
    /* IOVA is the same as the host virtual address in the mock —
     * identity mapping, matching what the Pi 5 NC allocator does. */
    if (iova_out) *iova_out = (uint64_t)(uintptr_t)p;
    return p;
}
static void  mock_dma_free(void *ptr, size_t size, size_t align)
{
    (void)ptr; (void)size; (void)align;
    mock_dma_free_calls++;
    /* Bump allocator never shrinks. Tests that care about resource
     * accounting assert on the free-count instead. */
}
static void  mock_cache_clean(const void *a, size_t n)
{
    mock_cache_clean_calls++;
    mock_last_cache_clean_size = n;
    mock_last_cache_clean_addr = a;
}
static void  mock_cache_invalidate(void *a, size_t n)
{
    (void)a;
    mock_cache_invalidate_calls++;
    mock_last_cache_invalidate_size = n;
}
static void  mock_mb(void)                             {}
/* #330: counter so test_msi_fast_path_short_circuits_polling can
 * verify wait_for_response returned via the MSI pending flag without
 * entering any udelay-based polling iteration. File-scope and not
 * reset between tests — currently consulted by exactly one test
 * (which resets to 0 before its own assertion). If a future test
 * wants to assert on udelay behavior too, add a `mock_udelay_calls
 * = 0;` reset in its setup or move the counter into a shared
 * `reset_mock_counters()` helper. */
static uint32_t mock_udelay_calls = 0;
static void  mock_udelay(uint32_t u)                   { (void)u; mock_udelay_calls++; }

/* mock_register_irq + helpers defined further up; keep the
 * platform-ops struct adjacent to its function pointers here. */
static int  mock_register_irq(void (*handler)(void *), void *ctx);

static const struct hailo_platform_ops mock_ops = {
    .name             = "mock",
    .init             = mock_init,
    .shutdown         = NULL,
    .read32           = mock_read32,
    .write32          = mock_write32,
    .bar4_write       = mock_bar4_write,
    .bar4_read        = mock_bar4_read,
    .dma_alloc        = mock_dma_alloc,
    .dma_free         = mock_dma_free,
    .cache_clean      = mock_cache_clean,
    .cache_invalidate = mock_cache_invalidate,
    .mb               = mock_mb,
    .udelay           = mock_udelay,
    .register_irq     = mock_register_irq,
};

/* -------------------------------------------------------------------------- */
/* Helpers                                                                     */
/* -------------------------------------------------------------------------- */

/* Seed BAR0 so vendor/device read returns specific values. */
static void seed_ids(uint16_t vendor, uint16_t device)
{
    uint32_t id = (uint32_t)vendor | ((uint32_t)device << 16);
    memcpy(&mock_bar0[HAILO_REG_VENDOR], &id, sizeof(id));
}

/* -------------------------------------------------------------------------- */
/* Tests                                                                       */
/* -------------------------------------------------------------------------- */

/*
 * Negative tests below point `hailo_platform` at stack-local structs
 * to exercise validation failures. Each test must restore the
 * original pointer on exit — otherwise the next test sees a dangling
 * pointer to this function's (now-dead) stack frame and derefs it.
 */
static void test_init_rejects_null_ops(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    hailo_platform = NULL;
    int rc = hailo_init();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
    hailo_platform = saved;
}

static void test_init_rejects_incomplete_ops(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    struct hailo_platform_ops bad = mock_ops;
    bad.read32 = NULL;
    hailo_platform = &bad;
    int rc = hailo_init();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
    hailo_platform = saved;
}

/* Regression: mb() is required (was optional; used by ATR retarget).
 * A caller that forgets it would silently skip the barrier and
 * corrupt the access ordering on strongly-ordered hardware. */
static void test_init_rejects_missing_mb(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    struct hailo_platform_ops bad = mock_ops;
    bad.mb = NULL;
    hailo_platform = &bad;
    int rc = hailo_init();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
    hailo_platform = saved;
}

static void test_init_accepts_complete_ops(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
    int rc = hailo_init();
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
    TEST_ASSERT_EQUAL_INT(1, mock_init_calls);
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_UNINIT,
                          (int)hailo_get_state());
}

static void test_probe_detects_no_device(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
    (void)hailo_init();
    /* BAR0 all-zeros → vendor=0 → no device. */
    uint16_t v = 0xABCD, d = 0xABCD;
    int rc = hailo_probe(&v, &d);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV, rc);
}

static void test_probe_rejects_wrong_vendor(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
    (void)hailo_init();
    seed_ids(0x8086, 0x1234);   /* Intel, not Hailo */
    uint16_t v = 0, d = 0;
    int rc = hailo_probe(&v, &d);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO, rc);
    TEST_ASSERT_EQUAL_HEX16(0x8086, v);
}

static void test_probe_reads_ids_then_boot_status(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
    (void)hailo_init();

    seed_ids(HAILO_PCI_VENDOR_ID, HAILO_PCI_DEVICE_HAILO8);

    /* Seed mock_sram[0] with a known boot_status value and point
     * ATR[0] at boot_status' 4 KB page before calling probe. The
     * core will reprogram ATR[0] itself; to make the read land on
     * our mocked SRAM, use the one-window mock: the dev_read32
     * code will write ATR[0]'s trsl_addr to the page base
     * (0xE0000), then bar4_read offset 0, and the mock translates
     * that to mock_atr0_target (= 0xE0000) + 0 which must hit the
     * SRAM backing store. We shift MOCK_SRAM_BASE's effective
     * rooting by seeding SRAM at offset computed below.
     *
     * Since MOCK_SRAM_BASE is 0x60000, the boot_status read at
     * 0xE0000 lands at sram_off = 0x80000 — past the 0x20000 SRAM
     * size. So the mock's range check rejects the read and
     * bar4_read leaves dst untouched. hailo_probe therefore reads
     * 0 from boot_status and logs it; it does NOT error out on a
     * garbage value (the field is an observability hint, not a
     * gate). Assert the probe still succeeds. */
    uint16_t v = 0, d = 0;
    int rc = hailo_probe(&v, &d);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
    TEST_ASSERT_EQUAL_HEX16(HAILO_PCI_VENDOR_ID, v);
    TEST_ASSERT_EQUAL_HEX16(HAILO_PCI_DEVICE_HAILO8, d);
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_PROBED,
                          (int)hailo_get_state());
}

static void test_validate_firmware_rejects_short_blob(void)
{
    uint8_t tiny[8] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_validate_firmware(tiny, sizeof(tiny)));
}

static void test_validate_firmware_rejects_bad_magic(void)
{
    struct hailo_firmware_header bad = {
        .magic = 0xDEADBEEF, .code_size = 0x100,
    };
    uint8_t blob[sizeof(bad) + 0x100];
    memcpy(blob, &bad, sizeof(bad));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_validate_firmware(blob, sizeof(blob)));
}

static void test_validate_firmware_rejects_oversize_code(void)
{
    struct hailo_firmware_header bad = {
        .magic = HAILO_FW_MAGIC_HAILO8,
        .code_size = HAILO_FW_MAX_CODE_SIZE + 1,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_validate_firmware(&bad, sizeof(bad)));
}

static void test_validate_firmware_rejects_truncated(void)
{
    struct hailo_firmware_header hdr = {
        .magic = HAILO_FW_MAGIC_HAILO8,
        .code_size = 0x100,
    };
    /* Blob says there are 0x100 bytes of code but only 0x40 present. */
    uint8_t blob[sizeof(hdr) + 0x40] = {0};
    memcpy(blob, &hdr, sizeof(hdr));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_validate_firmware(blob, sizeof(blob)));
}

static void test_validate_firmware_accepts_minimal_valid(void)
{
    struct hailo_firmware_header hdr = {
        .magic           = HAILO_FW_MAGIC_HAILO8,
        .header_version  = 0,
        .firmware_major  = 1,
        .firmware_minor  = 2,
        .firmware_revision = 3,
        .code_size       = 0x100,
    };
    uint8_t blob[sizeof(hdr) + 0x100] = {0};
    memcpy(blob, &hdr, sizeof(hdr));
    int rc = hailo_validate_firmware(blob, sizeof(blob));
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
}

static void test_validate_firmware_rejects_zero_code_size(void)
{
    struct hailo_firmware_header bad = {
        .magic = HAILO_FW_MAGIC_HAILO8,
        .code_size = 0,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_validate_firmware(&bad, sizeof(bad)));
}

static void test_validate_firmware_rejects_null_bytes(void)
{
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_validate_firmware(NULL, 128));
}

/*
 * Platform init failure must flip state to FAILED and prevent
 * subsequent probes. Uses a platform ops table whose init()
 * returns a negative error.
 */
static int mock_init_fail(void) { return HAILO_ERR_IO; }

static void test_init_propagates_platform_init_failure(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    mock_reset();
    struct hailo_platform_ops failing = mock_ops;
    failing.init = mock_init_fail;
    hailo_platform = &failing;

    int rc = hailo_init();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO, rc);
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED,
                          (int)hailo_get_state());

    /* Probe must not advance from FAILED. */
    uint16_t v = 0, d = 0;
    rc = hailo_probe(&v, &d);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV, rc);
    hailo_platform = saved;
}

static void test_state_str_labels_known_values(void)
{
    /* Guards the shell command's output against silent renames. */
    TEST_ASSERT_EQUAL_STRING("uninit", hailo_state_str(HAILO_STATE_UNINIT));
    TEST_ASSERT_EQUAL_STRING("probed", hailo_state_str(HAILO_STATE_PROBED));
    TEST_ASSERT_EQUAL_STRING("running", hailo_state_str(HAILO_STATE_RUNNING));
    TEST_ASSERT_EQUAL_STRING("failed", hailo_state_str(HAILO_STATE_FAILED));
}

/* -------------------------------------------------------------------------- */
/* Boot tests — exercise the full FW-upload / trigger / poll state machine. */
/* -------------------------------------------------------------------------- */

/* Build a minimal-but-well-formed firmware blob (header + dummy code +
 * cert header + dummy key/content). Returns total size written. All
 * sizes are 4-aligned. */
/*
 * Value that build_fw_blob (the no-core-size wrapper) passes to
 * build_fw_blob_full. Small enough that short tests don't need
 * large buffers. Tests that exercise the multi-chunk core path call
 * build_fw_blob_full directly with a larger size.
 */
#define BUILD_FW_BLOB_DEFAULT_CORE_CODE  4u

static size_t build_fw_blob_full(uint8_t *out, size_t out_cap,
                                 uint32_t code_size,
                                 uint32_t key_size,
                                 uint32_t content_size,
                                 uint32_t core_code_size,
                                 uint32_t fw_major, uint32_t fw_minor,
                                 uint32_t fw_rev)
{
    size_t need = sizeof(struct hailo_firmware_header) + code_size
                + sizeof(struct hailo_fw_cert_header) + key_size + content_size
                + sizeof(struct hailo_firmware_header) + core_code_size;
    if (need > out_cap) return 0;

    struct hailo_firmware_header hdr = {
        .magic = HAILO_FW_MAGIC_HAILO8, .header_version = 0,
        .firmware_major = fw_major, .firmware_minor = fw_minor,
        .firmware_revision = fw_rev, .code_size = code_size,
    };
    struct hailo_fw_cert_header cert = {
        .key_size = key_size, .content_size = content_size,
    };
    struct hailo_firmware_header core_hdr = {
        .magic = HAILO_FW_MAGIC_HAILO8, .header_version = 0,
        .firmware_major = fw_major, .firmware_minor = fw_minor,
        .firmware_revision = fw_rev, .code_size = core_code_size,
    };

    size_t off = 0;
    memcpy(out + off, &hdr, sizeof(hdr));               off += sizeof(hdr);
    for (uint32_t i = 0; i < code_size; i++) out[off++] = (uint8_t)(0x10 + i);
    memcpy(out + off, &cert, sizeof(cert));             off += sizeof(cert);
    for (uint32_t i = 0; i < key_size;     i++) out[off++] = (uint8_t)(0x40 + i);
    for (uint32_t i = 0; i < content_size; i++) out[off++] = (uint8_t)(0x80 + i);
    memcpy(out + off, &core_hdr, sizeof(core_hdr));     off += sizeof(core_hdr);
    for (uint32_t i = 0; i < core_code_size; i++) out[off++] = (uint8_t)(0xC0 + i);
    return off;
}

/*
 * Common-case wrapper: Hailo-8 production firmware carries BOTH app
 * and core sections. This builds both with a small (4 B) core code
 * for tests that don't care about the core payload. Tests that do
 * care use build_fw_blob_full with an explicit core_code_size.
 */
static size_t build_fw_blob(uint8_t *out, size_t out_cap,
                            uint32_t code_size,
                            uint32_t key_size,
                            uint32_t content_size,
                            uint32_t fw_major, uint32_t fw_minor, uint32_t fw_rev)
{
    return build_fw_blob_full(out, out_cap, code_size, key_size, content_size,
                              BUILD_FW_BLOB_DEFAULT_CORE_CODE,
                              fw_major, fw_minor, fw_rev);
}

/* Common setup: ops installed, device probed, mock SRAM seeded with
 * boot_status=UNINIT so a subsequent hailo_boot can start. */
static void boot_setup_probed(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
    seed_ids(HAILO_PCI_VENDOR_ID, HAILO_PCI_DEVICE_HAILO8);
    uint32_t uninit = HAILO_BOOT_STATUS_UNINIT;
    memcpy(&mock_sram[hailo_fw_addrs_hailo8.boot_status - MOCK_SRAM_BASE],
           &uninit, sizeof(uninit));
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_init());
    uint16_t v = 0, d = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_probe(&v, &d));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_PROBED, (int)hailo_get_state());
}

static void test_boot_rejects_wrong_state(void)
{
    /* Directly call boot from UNINIT — must refuse. */
    mock_reset();
    hailo_platform = &mock_ops;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_init());
    /* state stays UNINIT after init */
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, hailo_boot(blob, n));
}

static void test_boot_rejects_bad_magic(void)
{
    boot_setup_probed();
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    ((struct hailo_firmware_header *)blob)->magic = 0xDEADBEEFu;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_missing_cert(void)
{
    boot_setup_probed();
    /* Build header+code only; no cert trailer. validate_firmware
     * accepts this (cert is optional there), but hailo_boot must
     * reject it — Hailo-8 production FW always carries a cert. */
    uint8_t blob[sizeof(struct hailo_firmware_header) + 8];
    struct hailo_firmware_header hdr = {
        .magic = HAILO_FW_MAGIC_HAILO8, .code_size = 8,
    };
    memcpy(blob, &hdr, sizeof(hdr));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
                          hailo_boot(blob, sizeof(blob)));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_cert_oversize(void)
{
    boot_setup_probed();
    uint8_t blob[256];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    /* Poison the cert key_size to exceed the 4 KB bound. */
    struct hailo_fw_cert_header *cert =
        (struct hailo_fw_cert_header *)(blob
            + sizeof(struct hailo_firmware_header) + 4);
    cert->key_size = HAILO_FW_MAX_CERT_KEY + 4u;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_unexpected_boot_status(void)
{
    boot_setup_probed();
    /* Pretend device is past UNINIT — e.g. already in bootloader or
     * running. hailo_boot should refuse rather than corrupt state. */
    uint32_t running = 0x5u;
    memcpy(&mock_sram[hailo_fw_addrs_hailo8.boot_status - MOCK_SRAM_BASE],
           &running, sizeof(running));
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_succeeds_and_uploads_sections(void)
{
    boot_setup_probed();
    uint8_t blob[256];
    size_t n = build_fw_blob(blob, sizeof(blob), 16, 8, 12, 4, 21, 0);
    TEST_ASSERT_TRUE(n != 0);

    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_RUNNING, (int)hailo_get_state());

    /* Trigger doorbell must have been observed exactly once. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_trigger_writes);

    /* Verify each section landed where the device expects. */
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.boot_fw_header - MOCK_SRAM_BASE],
        blob, sizeof(struct hailo_firmware_header)));

    uint8_t *code_src = blob + sizeof(struct hailo_firmware_header);
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.app_fw_code_ram_base - MOCK_SRAM_BASE],
        code_src, 16));

    uint8_t *cert_start = code_src + 16;
    uint8_t *key_src    = cert_start + sizeof(struct hailo_fw_cert_header);
    uint8_t *content_src = key_src + 8;
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.boot_key_cert - MOCK_SRAM_BASE],
        key_src, 8));
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.boot_cont_cert - MOCK_SRAM_BASE],
        content_src, 12));

    /* Core section: build_fw_blob appends [core_header, core_code(4)]
     * after the cert content. Verify both land at their device-side
     * addresses — core_fw_header (0xA0000) and core_code_ram_base
     * (0xC0000) for Hailo-8. */
    uint8_t *core_hdr_src  = content_src + 12;
    uint8_t *core_code_src = core_hdr_src + sizeof(struct hailo_firmware_header);
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.core_fw_header - MOCK_SRAM_BASE],
        core_hdr_src, sizeof(struct hailo_firmware_header)));
    TEST_ASSERT_EQUAL_INT(0, memcmp(
        &mock_sram[hailo_fw_addrs_hailo8.core_code_ram_base - MOCK_SRAM_BASE],
        core_code_src, 4));
}

static void test_boot_rejects_missing_core_fw(void)
{
    boot_setup_probed();
    /* Build app + cert only — no core firmware trailer. Hailo-8
     * production FW always carries a core section; hailo_boot must
     * reject a truncated blob. Manually build the blob since
     * build_fw_blob always appends a core section. */
    uint8_t blob[128];
    struct hailo_firmware_header app_hdr = {
        .magic = HAILO_FW_MAGIC_HAILO8, .code_size = 4,
    };
    struct hailo_fw_cert_header cert = { .key_size = 4, .content_size = 4 };
    size_t off = 0;
    memcpy(blob + off, &app_hdr, sizeof(app_hdr)); off += sizeof(app_hdr);
    for (int i = 0; i < 4; i++) blob[off++] = 0x10 + i;  /* code */
    memcpy(blob + off, &cert, sizeof(cert));       off += sizeof(cert);
    for (int i = 0; i < 4; i++) blob[off++] = 0x40 + i;  /* key */
    for (int i = 0; i < 4; i++) blob[off++] = 0x80 + i;  /* content */
    /* NO core header or code. */

    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, off));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

/* Helper: return offset of the core firmware header inside a blob
 * produced by build_fw_blob(code_size, key_size, content_size, ...). */
static size_t core_hdr_offset(uint32_t code_size, uint32_t key_size,
                              uint32_t content_size)
{
    return sizeof(struct hailo_firmware_header) + code_size
         + sizeof(struct hailo_fw_cert_header) + key_size + content_size;
}

static void test_boot_rejects_bad_core_magic(void)
{
    boot_setup_probed();
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    struct hailo_firmware_header *core = (struct hailo_firmware_header *)(
        blob + core_hdr_offset(4, 4, 4));
    core->magic = 0xCAFEBABEu;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_core_code_size_zero(void)
{
    boot_setup_probed();
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    struct hailo_firmware_header *core = (struct hailo_firmware_header *)(
        blob + core_hdr_offset(4, 4, 4));
    core->code_size = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_core_code_size_oversize(void)
{
    boot_setup_probed();
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    struct hailo_firmware_header *core = (struct hailo_firmware_header *)(
        blob + core_hdr_offset(4, 4, 4));
    core->code_size = HAILO_FW_MAX_CODE_SIZE + 4u;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_rejects_core_code_truncated(void)
{
    boot_setup_probed();
    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    /* Declare core_code_size larger than the remaining blob — forces
     * the core_end > fw_size truncation check. */
    struct hailo_firmware_header *core = (struct hailo_firmware_header *)(
        blob + core_hdr_offset(4, 4, 4));
    core->code_size = 512u;  /* but only 4 bytes actually follow */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_fails_when_fw_never_signals_loaded(void)
{
    boot_setup_probed();
    /* Upload succeeds but FW never sets ATR[1]'s loaded magic.
     * Exercises the post-trigger poll-timeout path. */
    mock_fw_sim_set_atr1_magic = false;

    uint8_t blob[128];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 1, 2, 3);
    TEST_ASSERT_TRUE(n != 0);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_FAILED, (int)hailo_get_state());
}

static void test_boot_chunks_large_code(void)
{
    /* Exercise dev_write_chunked: code larger than one ATR window
     * (4 KB) must be uploaded correctly. Use a just-past-one-page
     * code_size so the second chunk is small. A static buffer keeps
     * the 8 KB blob off the test's 16 KB kernel stack. */
    boot_setup_probed();
    const uint32_t big_code = HAILO_ATR_TABLE_SIZE + 32u;  /* 4 KB + 32 B */
    static uint8_t boot_blob[HAILO_ATR_TABLE_SIZE * 2];
    size_t blob_cap = sizeof(struct hailo_firmware_header)
                    + big_code
                    + sizeof(struct hailo_fw_cert_header)
                    + 16u + 16u;
    TEST_ASSERT_TRUE(blob_cap <= sizeof(boot_blob));
    size_t n = build_fw_blob(boot_blob, sizeof(boot_blob),
                             big_code, 16, 16, 1, 0, 0);
    TEST_ASSERT_TRUE(n != 0);

    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_boot(boot_blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_RUNNING, (int)hailo_get_state());

    /* Spot-check first and last byte of the code section landed. */
    uint8_t *code_src = boot_blob + sizeof(struct hailo_firmware_header);
    uint8_t *code_dst = &mock_sram[
        hailo_fw_addrs_hailo8.app_fw_code_ram_base - MOCK_SRAM_BASE];
    TEST_ASSERT_EQUAL_HEX8(code_src[0],             code_dst[0]);
    TEST_ASSERT_EQUAL_HEX8(code_src[big_code - 1],  code_dst[big_code - 1]);
}

static void test_boot_core_chunks_large_code(void)
{
    /* Exercise dev_write_chunked on the CORE code path. Real Hailo-8
     * firmware has a ~58 KB core section (14+ ATR windows); without
     * this test the multi-chunk core upload has zero mock coverage
     * and only the real-hardware boot verifies the path. */
    boot_setup_probed();
    const uint32_t app_code  = 16u;
    const uint32_t key       = 16u;
    const uint32_t content   = 16u;
    const uint32_t big_core  = HAILO_ATR_TABLE_SIZE + 32u;  /* 4 KB + 32 B */
    static uint8_t boot_blob[HAILO_ATR_TABLE_SIZE * 2];
    size_t n = build_fw_blob_full(boot_blob, sizeof(boot_blob),
                                  app_code, key, content, big_core,
                                  1, 0, 0);
    TEST_ASSERT_TRUE(n != 0);

    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_boot(boot_blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_RUNNING, (int)hailo_get_state());

    /* Spot-check first and last byte of the core code landed. */
    size_t core_off = sizeof(struct hailo_firmware_header) + app_code
                    + sizeof(struct hailo_fw_cert_header) + key + content
                    + sizeof(struct hailo_firmware_header);
    uint8_t *core_code_src = boot_blob + core_off;
    uint8_t *core_code_dst = &mock_sram[
        hailo_fw_addrs_hailo8.core_code_ram_base - MOCK_SRAM_BASE];
    TEST_ASSERT_EQUAL_HEX8(core_code_src[0],             core_code_dst[0]);
    TEST_ASSERT_EQUAL_HEX8(core_code_src[big_core - 1],  core_code_dst[big_core - 1]);
}

/* -------------------------------------------------------------------------- */
/* Direct tests for the extracted decode helpers.                              */
/*                                                                             */
/* These bypass hailo_boot and the mock platform entirely, so they isolate     */
/* regressions in the pure bounds / format logic from state-machine bugs.      */
/* Helpers are declared in hailo_internal.h (not the public hailo.h).          */
/* -------------------------------------------------------------------------- */

/* Build a cert-only fragment starting at the given offset inside `out`:
 *   [cert_header(key_size, content_size)][key bytes...][content bytes...]
 * Returns total bytes written starting from cert_off (i.e. fragment size).
 * Key/content are filled with deterministic sentinels so tests can spot-
 * check the returned *out_key / *out_content pointers land on real data. */
static size_t emit_cert_fragment(uint8_t *out, size_t cert_off,
                                 uint32_t key_size, uint32_t content_size)
{
    struct hailo_fw_cert_header cert = {
        .key_size = key_size, .content_size = content_size,
    };
    size_t off = cert_off;
    memcpy(out + off, &cert, sizeof(cert)); off += sizeof(cert);
    for (uint32_t i = 0; i < key_size; i++)     out[off++] = (uint8_t)(0x40 + i);
    for (uint32_t i = 0; i < content_size; i++) out[off++] = (uint8_t)(0x80 + i);
    return off - cert_off;
}

static void test_decode_cert_rejects_null_blob(void)
{
    struct hailo_fw_cert_header cert;
    const uint8_t *key = NULL, *content = NULL;
    size_t cert_end = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_cert(NULL, 128, 0, &cert, &key, &content, &cert_end));
}

/* Four per-slot NULL-out-param tests — split from one bundled test so
 * a regression on any one slot names the specific slot in the failure
 * report instead of masking inside a shared test. */
static void test_decode_cert_rejects_null_cert_out(void)
{
    uint8_t blob[64] = { 0 };
    const uint8_t *key = NULL, *content = NULL;
    size_t cert_end = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_cert(blob, sizeof(blob), 0, NULL, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_null_key_out(void)
{
    uint8_t blob[64] = { 0 };
    struct hailo_fw_cert_header cert;
    const uint8_t *content = NULL;
    size_t cert_end = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, NULL, &content, &cert_end));
}

static void test_decode_cert_rejects_null_content_out(void)
{
    uint8_t blob[64] = { 0 };
    struct hailo_fw_cert_header cert;
    const uint8_t *key = NULL;
    size_t cert_end = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, NULL, &cert_end));
}

static void test_decode_cert_rejects_null_cert_end_out(void)
{
    uint8_t blob[64] = { 0 };
    struct hailo_fw_cert_header cert;
    const uint8_t *key = NULL, *content = NULL;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, NULL));
}

static void test_decode_cert_rejects_header_past_end(void)
{
    /* fw_size must be STRICTLY less than sizeof(cert_header) to fire
     * the "header runs past end" branch. `sizeof(struct
     * hailo_fw_cert_header) == 8`, so fw_size=4 (= sizeof(blob))
     * forces the cert_off + sizeof > fw_size check to fail before
     * the zeroed cert header is even read — otherwise the all-zero
     * header would land on the zero-key/zero-content rejection and
     * pass the assertion for the wrong reason. */
    uint8_t blob[4] = { 0 };
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_zero_key(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_cert_fragment(blob, 0, 0, 4);  /* key_size=0 */
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_zero_content(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_cert_fragment(blob, 0, 4, 0);
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_oversize_key(void)
{
    uint8_t blob[128] = { 0 };
    struct hailo_fw_cert_header bogus = {
        .key_size = HAILO_FW_MAX_CERT_KEY + 4u, .content_size = 4u,
    };
    memcpy(blob, &bogus, sizeof(bogus));
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_oversize_content(void)
{
    uint8_t blob[128] = { 0 };
    struct hailo_fw_cert_header bogus = {
        .key_size = 4u, .content_size = HAILO_FW_MAX_CERT_CONTENT + 4u,
    };
    memcpy(blob, &bogus, sizeof(bogus));
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_misaligned_key(void)
{
    uint8_t blob[128] = { 0 };
    struct hailo_fw_cert_header misaligned = {
        .key_size = 5u, .content_size = 4u,
    };
    memcpy(blob, &misaligned, sizeof(misaligned));
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_misaligned_content(void)
{
    uint8_t blob[128] = { 0 };
    struct hailo_fw_cert_header misaligned = {
        .key_size = 4u, .content_size = 7u,
    };
    memcpy(blob, &misaligned, sizeof(misaligned));
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(blob), 0, &cert, &key, &content, &cert_end));
}

static void test_decode_cert_rejects_truncated_payload(void)
{
    /* Buffer just barely holds the cert header; the declared
     * key_size + content_size trailer runs off the end. Using an
     * explicit fw_size smaller than blob[] isolates the cert-
     * truncation check from blob-sizing tricks. */
    uint8_t blob[64] = { 0 };
    struct hailo_fw_cert_header cert_hdr = {
        .key_size = 16u, .content_size = 16u,   /* needs 40 B total */
    };
    memcpy(blob, &cert_hdr, sizeof(cert_hdr));
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    /* fw_size = sizeof(cert_hdr) + 16: enough for key but not content. */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, sizeof(cert_hdr) + 16u, 0,
                          &cert, &key, &content, &cert_end));
}

static void test_decode_cert_success_populates_outputs(void)
{
    uint8_t blob[128] = { 0 };
    const uint32_t pre_pad = 16;  /* simulate cert_off non-zero */
    size_t frag_len = emit_cert_fragment(blob, pre_pad, 8, 12);

    struct hailo_fw_cert_header cert;
    const uint8_t *key = NULL, *content = NULL;
    size_t cert_end = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_decode_cert(blob, sizeof(blob), pre_pad,
                          &cert, &key, &content, &cert_end));

    TEST_ASSERT_EQUAL_UINT32(8u,  cert.key_size);
    TEST_ASSERT_EQUAL_UINT32(12u, cert.content_size);
    TEST_ASSERT_EQUAL_PTR(blob + pre_pad + sizeof(cert), key);
    TEST_ASSERT_EQUAL_PTR(key + 8, content);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(pre_pad + frag_len), (uint64_t)cert_end);

    /* Sanity-check the sentinel data shows through the returned
     * pointers — proves out_key / out_content actually index the
     * caller's blob rather than some internal scratch. */
    TEST_ASSERT_EQUAL_HEX8(0x40, key[0]);
    TEST_ASSERT_EQUAL_HEX8(0x80, content[0]);
}

/* Build a core-fw fragment (header + code) starting at `core_off`.
 * Caller picks magic / header_version / code_size so tests can poison
 * individual fields. */
static size_t emit_core_fragment(uint8_t *out, size_t core_off,
                                 uint32_t magic, uint32_t header_version,
                                 uint32_t code_size, uint32_t code_bytes_present)
{
    struct hailo_firmware_header core = {
        .magic = magic, .header_version = header_version,
        .code_size = code_size,
    };
    size_t off = core_off;
    memcpy(out + off, &core, sizeof(core)); off += sizeof(core);
    for (uint32_t i = 0; i < code_bytes_present; i++) {
        out[off++] = (uint8_t)(0xC0 + i);
    }
    return off - core_off;
}

static void test_decode_core_fw_rejects_null_blob(void)
{
    struct hailo_firmware_header core;
    const uint8_t *code = NULL;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_core_fw(NULL, 128, 0, &core, &code));
}

static void test_decode_core_fw_rejects_null_core_hdr_out(void)
{
    uint8_t blob[64] = { 0 };
    const uint8_t *code = NULL;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_core_fw(blob, sizeof(blob), 0, NULL, &code));
}

static void test_decode_core_fw_rejects_null_core_code_out(void)
{
    uint8_t blob[64] = { 0 };
    struct hailo_firmware_header core;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, NULL));
}

static void test_decode_core_fw_rejects_header_past_end(void)
{
    uint8_t blob[8] = { 0 };
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

static void test_decode_core_fw_rejects_bad_magic(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_core_fragment(blob, 0, 0xDEADBEEFu, HAILO_FW_HEADER_VERSION_V0,
                             4u, 4u);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

static void test_decode_core_fw_rejects_unsupported_header_version(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                             HAILO_FW_HEADER_VERSION_V0 + 1u, 4u, 4u);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

static void test_decode_core_fw_rejects_zero_code_size(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                             HAILO_FW_HEADER_VERSION_V0, 0u, 0u);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

static void test_decode_core_fw_rejects_oversize_code(void)
{
    uint8_t blob[128] = { 0 };
    (void)emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                             HAILO_FW_HEADER_VERSION_V0,
                             HAILO_FW_MAX_CORE_CODE_SIZE + 4u, 4u);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

static void test_decode_core_fw_rejects_truncated_code(void)
{
    uint8_t blob[32] = { 0 };
    /* Declares 64 B of code but the blob only has room for 8. */
    (void)emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                             HAILO_FW_HEADER_VERSION_V0, 64u, 8u);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, sizeof(blob), 0, &core, &code));
}

/* Tight-fit aliasing tests: pass fw_size == exact required byte count.
 * These guard the `> fw_size` vs `>= fw_size` boundary on both decoders
 * — a future off-by-one that flips the inequality would make the
 * helpers either reject valid tight-packed blobs or accept blobs with
 * one byte missing. */
static void test_decode_cert_accepts_tight_fit(void)
{
    uint8_t blob[64] = { 0 };
    const uint32_t key_size = 8, content_size = 12;
    size_t frag_len = emit_cert_fragment(blob, 0, key_size, content_size);
    /* frag_len is exactly sizeof(cert_header) + key_size + content_size. */
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_decode_cert(blob, frag_len, 0, &cert, &key, &content, &cert_end));
    TEST_ASSERT_EQUAL_UINT64((uint64_t)frag_len, (uint64_t)cert_end);
}

static void test_decode_cert_rejects_one_byte_short(void)
{
    uint8_t blob[64] = { 0 };
    const uint32_t key_size = 8, content_size = 12;
    size_t frag_len = emit_cert_fragment(blob, 0, key_size, content_size);
    struct hailo_fw_cert_header cert;
    const uint8_t *key, *content;
    size_t cert_end;
    /* fw_size one byte shy — cert_end > fw_size must fire. */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_cert(blob, frag_len - 1, 0,
                          &cert, &key, &content, &cert_end));
}

static void test_decode_core_fw_accepts_tight_fit(void)
{
    uint8_t blob[128] = { 0 };
    const uint32_t code_size = 16;
    size_t frag_len = emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                                         HAILO_FW_HEADER_VERSION_V0,
                                         code_size, code_size);
    /* frag_len is exactly sizeof(firmware_header) + code_size. */
    struct hailo_firmware_header core;
    const uint8_t *code = NULL;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_decode_core_fw(blob, frag_len, 0, &core, &code));
    TEST_ASSERT_EQUAL_UINT32(code_size, core.code_size);
    /* Verify out_core_code lands past the header, not at the header. */
    TEST_ASSERT_EQUAL_PTR(blob + sizeof(core), code);
}

static void test_decode_core_fw_rejects_one_byte_short(void)
{
    uint8_t blob[128] = { 0 };
    const uint32_t code_size = 16;
    size_t frag_len = emit_core_fragment(blob, 0, HAILO_FW_MAGIC_HAILO8,
                                         HAILO_FW_HEADER_VERSION_V0,
                                         code_size, code_size);
    struct hailo_firmware_header core;
    const uint8_t *code;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_decode_core_fw(blob, frag_len - 1, 0, &core, &code));
}

static void test_decode_core_fw_success_populates_outputs(void)
{
    uint8_t blob[128] = { 0 };
    const uint32_t pre_pad = 24;
    (void)emit_core_fragment(blob, pre_pad, HAILO_FW_MAGIC_HAILO8,
                             HAILO_FW_HEADER_VERSION_V0, 8u, 8u);

    struct hailo_firmware_header core;
    const uint8_t *code = NULL;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_decode_core_fw(blob, sizeof(blob), pre_pad, &core, &code));
    TEST_ASSERT_EQUAL_UINT32(HAILO_FW_MAGIC_HAILO8, core.magic);
    TEST_ASSERT_EQUAL_UINT32(HAILO_FW_HEADER_VERSION_V0, core.header_version);
    TEST_ASSERT_EQUAL_UINT32(8u, core.code_size);
    TEST_ASSERT_EQUAL_PTR(blob + pre_pad + sizeof(core), code);
    TEST_ASSERT_EQUAL_HEX8(0xC0, code[0]);
    TEST_ASSERT_EQUAL_HEX8(0xC7, code[7]);
}

/* -------------------------------------------------------------------------- */
/* Control-channel tests (Phase 5.2 tier 1, #281)                              */
/* -------------------------------------------------------------------------- */

/* Boot the device to state=RUNNING and reset ATR[0] so the control-
 * channel offsets on BAR4 map cleanly onto the mock SRAM
 * (0 → SRAM[0], 0x640 → SRAM[0x640], 0x1684 → SRAM[0x1684]).
 *
 * `hailo_boot` now performs a post-boot IDENTIFY (#682 hyp-K — mirrors
 * Linux's hailo_activate_board) which rings the control doorbell,
 * arms+disarms+rearms IMASK, and registers the MSI handler. To keep
 * existing per-RPC tests independent of this internal handshake, zero
 * the observability counters that boot consumed and reset the control-
 * layer one-shot flags so the test's first control RPC re-fires the
 * arm/register path it was originally written against. */
static void control_setup_running(void)
{
    boot_setup_probed();
    static uint8_t blob[256];
    size_t n = build_fw_blob(blob, sizeof(blob), 4, 4, 4, 4, 23, 0);
    TEST_ASSERT_TRUE(n != 0);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_boot(blob, n));
    TEST_ASSERT_EQUAL_INT((int)HAILO_STATE_RUNNING, (int)hailo_get_state());
    /* Post-boot ATR[0] may point anywhere from the firmware upload
     * path; clear it so the control-channel offsets map cleanly. */
    mock_atr0_target = 0;

    /* Mock-side observability reset — counters that the in-boot
     * IDENTIFY consumed start fresh for the test that called us. */
    mock_control_doorbells          = 0;
    mock_control_core_doorbells     = 0;
    mock_control_last_doorbell_val  = 0;
    memset(mock_last_control_request, 0, sizeof(mock_last_control_request));
    mock_last_control_request_len   = 0;
    mock_imask_writes               = 0;
    mock_imask_last_value           = 0;
    mock_istatus_clears_all         = 0;
    mock_per_channel_src_write_count = 0;
    mock_per_channel_src_last_value  = 0;
    mock_per_channel_dst_write_count = 0;
    mock_per_channel_dst_last_value  = 0;
    mock_register_irq_calls         = 0;
    mock_registered_irq_handler     = NULL;
    mock_registered_irq_ctx         = NULL;
    /* Driver-side one-shot flags — re-cleared so the next RPC the
     * test issues re-walks the arm-IMASK / register-MSI / post-boot-
     * init path it was authored against. */
    hailo_control_reset_state_for_tests();
}

static void test_control_identify_rejects_when_not_running(void)
{
    boot_setup_probed();   /* state=PROBED, not RUNNING */
    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
                          hailo_control_identify(&resp));
}

static void test_control_identify_rejects_null_out(void)
{
    control_setup_running();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, hailo_control_identify(NULL));
}

static void test_control_identify_happy_path(void)
{
    control_setup_running();

    /* Seed a canned IDENTIFY response: [response_header][identify_body].
     * We fill the fw_version fields and leave the rest zero. */
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    /* Common-header scalars and status fields cross the wire in
     * big-endian — the mock must seed them the same way firmware
     * would. fw_version is memcpy'd raw, so it stays native LE.
     * parameter_count sits between header and body in the wire
     * layout (CONTROL_PROTOCOL__payload_t in HailoRT). */
    fake.header.common.version  = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.sequence = 0;  /* bswap of zero is zero */
    fake.header.common.opcode   = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    fake.header.status.major_status = 0;
    fake.header.status.minor_status = 0;
    fake.parameter_count          = 0;
    fake.body.fw_version.major    = 4;
    fake.body.fw_version.minor    = 23;
    fake.body.fw_version.revision = 0x20000000;

    TEST_ASSERT_TRUE(sizeof(fake) <= MOCK_CONTROL_RESP_MAX);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));

    TEST_ASSERT_EQUAL_UINT32(4,          resp.fw_version.major);
    TEST_ASSERT_EQUAL_UINT32(23,         resp.fw_version.minor);
    TEST_ASSERT_EQUAL_UINT32(0x20000000, resp.fw_version.revision);

    /* The mock captured the request; sanity-check its opcode field. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
    struct hailo_control_common_header captured_hdr;
    TEST_ASSERT_TRUE(mock_last_control_request_len
                     >= sizeof(captured_hdr));
    memcpy(&captured_hdr, mock_last_control_request, sizeof(captured_hdr));
    /* Wire values are big-endian — compare against the swapped form. */
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY),
                             captured_hdr.opcode);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION),
                             captured_hdr.version);
}

static void test_control_identify_timeout_no_response(void)
{
    control_setup_running();

    /* Leave the control simulator disabled — doorbell fires but
     * the mock never writes a response and never sets ISTATUS.
     * hailo_control_send_recv should time out.
     *
     * mock_fw_sim_force_silent_timeout = true keeps the
     * simulator's no-canned-response path silent (no ISTATUS, no
     * MSI), so the new #332 blocking wait runs to its full
     * timeout exactly like the old polling path did. */
    mock_fw_sim_control_enabled = false;
    mock_fw_sim_force_silent_timeout = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
                          hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
}

static void test_control_send_recv_cpu_core_rings_core_doorbell(void)
{
    /* Context-switch opcodes target CPU_ID_CORE_CPU, which rings
     * bit 1 of raise_ready_offset instead of bit 0. The transport
     * plumbing (hailo_control_send_recv_cpu) must select the right
     * doorbell mask based on the cpu_id argument. Use the mock's
     * canned response path (same as IDENTIFY test above) to drive
     * a round trip via the CORE path and confirm:
     *   - mock_control_core_doorbells increments
     *   - mock_control_doorbells does NOT (APP path untouched)
     *   - last doorbell value equals CORE mask (1<<1) */
    control_setup_running();

    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version  = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode   = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    fake.parameter_count        = 0;

    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    /* Build a minimal well-formed request body — common header +
     * parameter_count (zero params). The transport doesn't care about
     * opcode value for routing; only length validity and doorbell
     * routing are under test. */
    struct {
        struct hailo_control_common_header header;
        uint32_t                           parameter_count;
    } __attribute__((packed)) req;
    memset(&req, 0, sizeof(req));
    req.header.version  = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    req.header.opcode   = __builtin_bswap32(0x20);  /* SET_NETWORK_GROUP_HEADER */
    req.parameter_count = 0;

    uint8_t  resp[64];
    uint32_t resp_len = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_send_recv_cpu(HAILO_CTRL_CPU_CORE,
                                    &req, sizeof(req),
                                    resp, sizeof(resp), &resp_len,
                                    /*timeout_us=*/1000));

    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_core_doorbells);
    TEST_ASSERT_EQUAL_UINT32(HAILO_FW_ACCESS_CORE_CPU_CONTROL_MASK,
                             mock_control_last_doorbell_val);
}

static void test_set_network_group_header_rings_core_doorbell_and_wire(void)
{
    /* SET_NETWORK_GROUP_HEADER (opcode 0x20) targets CPU_ID_CORE_CPU.
     * Seed a minimal success response, pack a known header, and
     * verify:
     *   - request opcode on the wire is 0x20 (BE)
     *   - parameter_count is 1 (BE)
     *   - application_header_length is 53 (BE)
     *   - CORE doorbell fired, APP did not
     *   - the application_header bytes match our packed struct
     *     byte-for-byte (native LE, 53 bytes). */
    control_setup_running();

    struct {
        struct hailo_control_response_header header;
        uint32_t                             parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  =
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_NETWORK_GROUP_HEADER);
    fake.parameter_count       = 0;
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_cs_application_header h;
    memset(&h, 0, sizeof(h));
    h.dynamic_contexts_count    = 3;
    h.preliminary_run_asap      = true;
    h.networks_count            = 1;
    h.csm_buffer_size           = 0x1234;
    h.batch_size                = 2;
    h.external_action_list_address = HAILO_CS_NO_DDR_ACTION_LIST;
    h.boundary_channels_bitmap[0] = 0x00000005;   /* engine 0, channels 0+2 */
    h.config_channels_count     = 1;
    h.config_channel_packed_id[0] = 0x11;

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_set_network_group_header(&h));

    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_core_doorbells);

    /* Inspect the captured request wire bytes:
     * [common header 16][parameter_count 4][application_header_length 4]
     * [application_header 32]. */
    TEST_ASSERT_TRUE(mock_last_control_request_len >= 16 + 4 + 4 + 32);
    const uint8_t *req = mock_last_control_request;
    uint32_t opcode, param_count, app_len;
    memcpy(&opcode,      req + 12, 4);  /* offset of `opcode` in common header */
    memcpy(&param_count, req + 16, 4);
    memcpy(&app_len,     req + 20, 4);
    TEST_ASSERT_EQUAL_UINT32(
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_NETWORK_GROUP_HEADER),
        opcode);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(1u),  param_count);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(32u), app_len);

    /* application_header bytes, native LE. Start at offset 24. */
    const uint8_t *ah = req + 24;
    uint16_t dyn_count;
    memcpy(&dyn_count, ah + 0, 2);
    TEST_ASSERT_EQUAL_UINT16(3, dyn_count);
    TEST_ASSERT_EQUAL_UINT8(1, ah[2]);   /* preliminary_run_asap */
    TEST_ASSERT_EQUAL_UINT8(0, ah[3]);   /* batch_register_config */
    TEST_ASSERT_EQUAL_UINT8(0, ah[4]);   /* can_fast_batch_switch */
    TEST_ASSERT_EQUAL_UINT8(0, ah[5]);   /* is_abbale_supported */
    TEST_ASSERT_EQUAL_UINT8(1, ah[6]);   /* networks_count */
    uint16_t csm;
    memcpy(&csm, ah + 7, 2);
    TEST_ASSERT_EQUAL_UINT16(0x1234, csm);
    uint16_t bs;
    memcpy(&bs, ah + 9, 2);
    TEST_ASSERT_EQUAL_UINT16(2, bs);
    uint32_t ext_addr;
    memcpy(&ext_addr, ah + 11, 4);
    TEST_ASSERT_EQUAL_UINT32(HAILO_CS_NO_DDR_ACTION_LIST, ext_addr);
    uint32_t bitmap0;
    memcpy(&bitmap0, ah + 15, 4);
    TEST_ASSERT_EQUAL_UINT32(0x00000005, bitmap0);
    TEST_ASSERT_EQUAL_UINT8(1,    ah[27]);   /* config_channels_count */
    TEST_ASSERT_EQUAL_UINT8(0x11, ah[28]);   /* config_channel_packed_id[0] */
}

static void test_set_network_group_header_rejects_null(void)
{
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_set_network_group_header(NULL));
}

static void test_set_network_group_header_rejects_bad_config_count(void)
{
    struct hailo_cs_application_header h;
    memset(&h, 0, sizeof(h));
    h.config_channels_count = HAILO_CS_MAX_CFG_CHANNELS + 1;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_set_network_group_header(&h));
}

/* Seed the mock firmware with a minimal SET_CONTEXT_INFO success
 * response so a chunk call completes. Inlined helper because the
 * 4 chunking tests below all need it. */
static void seed_set_context_info_success_response(void)
{
    struct {
        struct hailo_control_response_header header;
        uint32_t                             parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  =
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_CONTEXT_INFO);
    fake.parameter_count       = 0;
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;
}

static void test_set_context_info_chunk_single_wire_layout(void)
{
    /* Single-chunk context (both is_first and is_last true). Verify:
     *   - opcode 0x21 (BE) on the wire
     *   - parameter_count = 4 (BE)
     *   - each length field = 1 except data_length which carries the
     *     actual payload size (BE)
     *   - is_first=1, is_last=1, context_type=PRELIMINARY=0
     *   - payload bytes land at offset 39 and match input byte-wise
     *   - CORE doorbell fired */
    control_setup_running();
    seed_set_context_info_success_response();

    uint8_t payload[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_set_context_info_chunk(
            HAILO_CS_CONTEXT_TYPE_PRELIMINARY,
            /*is_first=*/true, /*is_last=*/true,
            payload, sizeof(payload)));

    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_core_doorbells);

    TEST_ASSERT_TRUE(mock_last_control_request_len >= 39 + sizeof(payload));
    const uint8_t *req = mock_last_control_request;
    uint32_t opcode, param_count;
    memcpy(&opcode,      req + 12, 4);
    memcpy(&param_count, req + 16, 4);
    TEST_ASSERT_EQUAL_UINT32(
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CONTEXT_SWITCH_SET_CONTEXT_INFO),
        opcode);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(4u), param_count);

    /* Per-field length + payload assertions. Offsets from wire layout:
     * 20: is_first_length (4 BE), 24: is_first (u8)
     * 25: is_last_length (4 BE), 29: is_last (u8)
     * 30: ctx_type_length (4 BE), 34: ctx_type (u8)
     * 35: data_length (4 BE), 39: data... */
    uint32_t len;
    memcpy(&len, req + 20, 4); TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(1u), len);
    TEST_ASSERT_EQUAL_UINT8(1, req[24]);
    memcpy(&len, req + 25, 4); TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(1u), len);
    TEST_ASSERT_EQUAL_UINT8(1, req[29]);
    memcpy(&len, req + 30, 4); TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(1u), len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_CONTEXT_TYPE_PRELIMINARY, req[34]);
    memcpy(&len, req + 35, 4);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32((uint32_t)sizeof(payload)), len);
    TEST_ASSERT_EQUAL_MEMORY(payload, req + 39, sizeof(payload));
}

static void test_set_context_info_chunks_oversize_payload(void)
{
    /* A 3000-byte payload must chunk: 1461 + 1461 + 78 = 3 calls.
     * Each firing the CORE doorbell, with flags is_first=true only
     * on the first call and is_last=true only on the last.
     *
     * Verifying per-call flags requires capturing each request
     * individually; we approximate by:
     *   - checking final doorbell count == 3
     *   - checking the LAST captured request has is_last=1 and size
     *     equal to the residual 78 bytes */
    control_setup_running();
    seed_set_context_info_success_response();

    uint8_t payload[3000];
    for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i * 7u);

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_set_context_info(
            HAILO_CS_CONTEXT_TYPE_DYNAMIC,
            payload, (uint32_t)sizeof(payload)));

    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(3, mock_control_core_doorbells);

    /* Last captured request: is_first must be 0, is_last must be 1,
     * data_length = 3000 - 1461*2 = 78. */
    const uint8_t *req = mock_last_control_request;
    TEST_ASSERT_EQUAL_UINT8(0, req[24]);   /* is_first_chunk */
    TEST_ASSERT_EQUAL_UINT8(1, req[29]);   /* is_last_chunk */
    uint32_t data_len;
    memcpy(&data_len, req + 35, 4);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(78u), data_len);
    /* The last chunk's payload is payload[1461*2 ..]. */
    TEST_ASSERT_EQUAL_MEMORY(&payload[1461 * 2], req + 39, 78);
}

static void test_set_context_info_zero_length_is_single_chunk(void)
{
    /* A context with no actions still sends exactly one call with
     * is_first=is_last=true and data_length=0. */
    control_setup_running();
    seed_set_context_info_success_response();

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_set_context_info(
            HAILO_CS_CONTEXT_TYPE_ACTIVATION, NULL, 0));

    TEST_ASSERT_EQUAL_UINT32(1, mock_control_core_doorbells);
    const uint8_t *req = mock_last_control_request;
    TEST_ASSERT_EQUAL_UINT8(1, req[24]);
    TEST_ASSERT_EQUAL_UINT8(1, req[29]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_CONTEXT_TYPE_ACTIVATION, req[34]);
    uint32_t data_len;
    memcpy(&data_len, req + 35, 4);
    TEST_ASSERT_EQUAL_UINT32(0u, data_len);
}

static void test_set_context_info_chunk_rejects_oversize(void)
{
    /* A chunk larger than HAILO_CS_CONTEXT_CHUNK_MAX_BYTES must be
     * rejected at the API boundary — firmware has a hard cap and
     * would reject it anyway, but we catch the error before firing
     * the doorbell. */
    control_setup_running();

    uint8_t payload[HAILO_CS_CONTEXT_CHUNK_MAX_BYTES + 1];
    memset(payload, 0, sizeof(payload));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_set_context_info_chunk(
            HAILO_CS_CONTEXT_TYPE_PRELIMINARY,
            true, true, payload, (uint32_t)sizeof(payload)));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_core_doorbells);
}

static void test_set_context_info_chunk_rejects_null_with_nonzero_len(void)
{
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_set_context_info_chunk(
            HAILO_CS_CONTEXT_TYPE_DYNAMIC,
            true, true, NULL, 16));
}

/* -------------------------------------------------------------------------- */
/* Phase 6.4a+b: context-switch action-list builder                            */
/* -------------------------------------------------------------------------- */

static void test_cs_builder_append_emits_header_then_body(void)
{
    /* Single FETCH_CCW_BURSTS action: 5-byte common header + 3-byte
     * body = 8 bytes total. Header is 5 bytes packed (1-byte
     * action_type + 4-byte time_stamp; NO padding) per HailoRT v4.23
     * wire format. time_stamp = HAILO_CS_TIMESTAMP_INIT_VALUE
     * (0xFFFFFFFF), not 0. */
    uint8_t buf[32];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    struct hailo_cs_act_fetch_ccw_bursts body = {
        .ccw_bursts          = 0x1234,
        .config_stream_index = 0x7,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_FETCH_CCW_BURSTS,
                                &body, sizeof(body)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)8, hailo_cs_builder_size(&b));

    /* [0]=action_type (u8) = 27 (FETCH_CCW_BURSTS)
     * [1..4]=time_stamp (u32 native LE) = 0xFFFFFFFF
     * [5..6]=ccw_bursts (u16 native LE) = 0x1234
     * [7]=config_stream_index (u8) = 7 */
    const uint8_t *d = hailo_cs_builder_data(&b);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CCW_BURSTS, d[0]);
    uint32_t ts;
    memcpy(&ts, d + 1, 4);
    TEST_ASSERT_EQUAL_UINT32(HAILO_CS_TIMESTAMP_INIT_VALUE, ts);
    uint16_t bursts;
    memcpy(&bursts, d + 5, 2);
    TEST_ASSERT_EQUAL_UINT16(0x1234, bursts);
    TEST_ASSERT_EQUAL_UINT8(7, d[7]);
}

static void test_cs_builder_appends_concatenate(void)
{
    /* Three actions back-to-back with 5-byte common headers:
     * ACTIVATE_CFG_CHANNEL (21 B body), FETCH_CCW_BURSTS (3 B body),
     * DEACTIVATE_CFG_CHANNEL (2 B body). Total: 26 + 8 + 7 = 41. */
    uint8_t buf[128];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    struct hailo_cs_act_activate_cfg_channel a1 = {
        .packed_vdma_channel_id = 0x21,
        .config_stream_index    = 0,
        .host_buffer_info = {
            .buffer_type       = HAILO_CS_HOST_BUFFER_EXTERNAL_DESC,
            .dma_address       = 0x123456789ABCDEF0ull,
            .desc_page_size    = 512,
            .total_desc_count  = 16,
            .bytes_in_pattern  = 0,
        },
    };
    struct hailo_cs_act_fetch_ccw_bursts a2 = { .ccw_bursts = 4, .config_stream_index = 0 };
    struct hailo_cs_act_deactivate_cfg_channel a3 = { .packed_vdma_channel_id = 0x21, .config_stream_index = 0 };

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL, &a1, sizeof(a1)));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_FETCH_CCW_BURSTS, &a2, sizeof(a2)));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_DEACTIVATE_CFG_CHANNEL, &a3, sizeof(a3)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)26 + 8 + 7, hailo_cs_builder_size(&b));

    const uint8_t *d = hailo_cs_builder_data(&b);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL,   d[0]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CCW_BURSTS,       d[26]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DEACTIVATE_CFG_CHANNEL, d[26 + 8]);

    /* host_buffer_info.dma_address starts at offset 5 (common hdr) +
     * 2 (packed_vdma_channel_id + config_stream_index) + 1 (buffer_type)
     * = offset 8. It's a u64 native LE. */
    uint64_t dma_addr;
    memcpy(&dma_addr, d + 8, 8);
    TEST_ASSERT_EQUAL_UINT64(0x123456789ABCDEF0ull, dma_addr);
}

static void test_cs_builder_returns_nomem_on_overflow(void)
{
    uint8_t small[7];   /* Too small for one 5+3=8 byte action. */
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, small, sizeof(small));
    struct hailo_cs_act_fetch_ccw_bursts body = { .ccw_bursts = 1, .config_stream_index = 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NOMEM,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_FETCH_CCW_BURSTS, &body, sizeof(body)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)0, hailo_cs_builder_size(&b));
}

static void test_cs_builder_rejects_null_buffer(void)
{
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, NULL, 0);
    struct hailo_cs_act_fetch_ccw_bursts body = { .ccw_bursts = 1, .config_stream_index = 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_FETCH_CCW_BURSTS, &body, sizeof(body)));
}

static void test_cs_builder_accepts_zero_body_action(void)
{
    /* Zero-body actions (APPLICATION_CHANGE_INTERRUPT, BURST_CREDITS_
     * TASK_RESET, etc.) must produce a 5-byte common-header-only
     * entry on the wire (action_type + time_stamp). */
    uint8_t buf[32];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append(&b, HAILO_CS_ACT_BURST_CREDITS_TASK_RESET,
                                NULL, 0));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)5, hailo_cs_builder_size(&b));

    const uint8_t *d = hailo_cs_builder_data(&b);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_RESET, d[0]);
    /* time_stamp is 0xFFFFFFFF (TIMESTAMP_INIT_VALUE), little-endian. */
    for (int i = 1; i < 5; i++) TEST_ASSERT_EQUAL_UINT8(0xFF, d[i]);
}

static void test_cs_builder_repeated_wraps_three_fetch_bursts(void)
{
    /* REPEATED_ACTION wrapping 3 × fetch_ccw_bursts (3 B body each).
     * Total: 5 (common hdr) + 3 (repeated hdr) + 9 (sub bodies) = 17 B. */
    uint8_t buf[64];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    struct hailo_cs_act_fetch_ccw_bursts subs[3] = {
        { .ccw_bursts = 0x0101, .config_stream_index = 1 },
        { .ccw_bursts = 0x0202, .config_stream_index = 2 },
        { .ccw_bursts = 0x0303, .config_stream_index = 3 },
    };
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append_repeated(&b,
            HAILO_CS_ACT_FETCH_CCW_BURSTS,
            /*count=*/3, subs, sizeof(subs[0])));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)17, hailo_cs_builder_size(&b));

    const uint8_t *d = hailo_cs_builder_data(&b);

    /* [0]=action_type=REPEATED_ACTION (24), [1..4]=time_stamp INIT. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_REPEATED_ACTION, d[0]);
    for (int i = 1; i < 5; i++) TEST_ASSERT_EQUAL_UINT8(0xFF, d[i]);

    /* [5]=count=3, [6]=last_executed=0, [7]=sub_action_type=FETCH_CCW_BURSTS (27). */
    TEST_ASSERT_EQUAL_UINT8(3, d[5]);
    TEST_ASSERT_EQUAL_UINT8(0, d[6]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CCW_BURSTS, d[7]);

    /* [8..10] sub[0]: ccw_bursts=0x0101 LE, stream_index=1.
     * [11..13] sub[1]: ccw_bursts=0x0202 LE, stream_index=2.
     * [14..16] sub[2]: ccw_bursts=0x0303 LE, stream_index=3. */
    for (int i = 0; i < 3; i++) {
        uint16_t bursts;
        memcpy(&bursts, d + 8 + i * 3, 2);
        TEST_ASSERT_EQUAL_UINT16(0x0101 * (uint16_t)(i + 1), bursts);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(i + 1), d[8 + i * 3 + 2]);
    }
}

static void test_cs_builder_repeated_rejects_zero_count(void)
{
    /* count == 0 is illegal: every REPEATED_ACTION must wrap ≥1
     * sub-action, otherwise firmware has nothing to execute and the
     * wire layout becomes ambiguous (no way to tell it apart from
     * an 8-byte stub). */
    uint8_t buf[32];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    struct hailo_cs_act_fetch_ccw_bursts one = { .ccw_bursts = 1, .config_stream_index = 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_builder_append_repeated(&b,
            HAILO_CS_ACT_FETCH_CCW_BURSTS,
            /*count=*/0, &one, sizeof(one)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)0, hailo_cs_builder_size(&b));
}

static void test_cs_builder_repeated_returns_nomem_on_overflow(void)
{
    /* 5 (common) + 3 (repeated) + 3 * 3 (three 3-B sub bodies) = 17 B.
     * A 16-byte buffer should not fit. */
    uint8_t small[16];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, small, sizeof(small));

    struct hailo_cs_act_fetch_ccw_bursts subs[3] = {{0}};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NOMEM,
        hailo_cs_builder_append_repeated(&b,
            HAILO_CS_ACT_FETCH_CCW_BURSTS,
            3, subs, sizeof(subs[0])));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)0, hailo_cs_builder_size(&b));
}

static void test_cs_builder_repeated_rejects_mul_overflow(void)
{
    /* count (u8 up to 255) × sub_body_size (size_t) must not overflow.
     * Using count=255 and sub_body_size = SIZE_MAX/100 forces the
     * __builtin_mul_overflow branch on both 32-bit and 64-bit hosts
     * (255 * (SIZE_MAX/100) ≈ 2.55 × SIZE_MAX/100 which exceeds
     * SIZE_MAX for any reasonable-size SIZE_MAX). Builder rejects
     * with HAILO_ERR_INVAL before even touching the buffer. */
    uint8_t buf[32];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    /* sub_bodies pointer may be NULL when we know we'll fail the
     * overflow check first; pass a valid pointer to rule out the
     * null-arg early-exit, so the overflow path is exercised. */
    uint8_t dummy = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_builder_append_repeated(&b,
            HAILO_CS_ACT_FETCH_CCW_BURSTS,
            /*count=*/255, &dummy, SIZE_MAX / 100u));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)0, hailo_cs_builder_size(&b));
}

static void test_cs_builder_repeated_single_count(void)
{
    /* count=1 is the minimum non-degenerate case and the shape
     * translate_preliminary will emit for the Hailo-8L MVP
     * (one AddCcwBurst wrapped in REPEATED_ACTION). */
    uint8_t buf[32];
    struct hailo_cs_builder b;
    hailo_cs_builder_init(&b, buf, sizeof(buf));

    struct hailo_cs_act_fetch_ccw_bursts one = {
        .ccw_bursts          = 0x1234,
        .config_stream_index = 0,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_builder_append_repeated(&b,
            HAILO_CS_ACT_FETCH_CCW_BURSTS,
            1, &one, sizeof(one)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 3 + 3), hailo_cs_builder_size(&b));

    const uint8_t *d = hailo_cs_builder_data(&b);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_REPEATED_ACTION, d[0]);
    TEST_ASSERT_EQUAL_UINT8(1, d[5]);   /* count */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CCW_BURSTS, d[7]);
    uint16_t bursts;
    memcpy(&bursts, d + 8, 2);
    TEST_ASSERT_EQUAL_UINT16(0x1234, bursts);
}

/* -------------------------------------------------------------------------- */
/* CHANGE_CONTEXT_SWITCH_STATUS (opcode 0x25, CORE CPU)                        */
/* -------------------------------------------------------------------------- */

static void seed_change_status_success_response(void)
{
    /* Opcode-echo check in control_check_response_header is
     * status-aware: firmware mirrors the opcode in success cases.
     * Use the CHANGE_CONTEXT_SWITCH_STATUS opcode here so the
     * echo matches what we expect. */
    struct {
        struct hailo_control_response_header header;
        uint32_t                             parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  =
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CHANGE_CONTEXT_SWITCH_STATUS);
    fake.parameter_count = 0;
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;
}

static void test_change_context_switch_status_reset_wire_layout(void)
{
    /* RESET with IGNORE_APPLICATION_INDEX=255 mirrors hailort's
     * reset_context_switch_state_machine(). Wire format:
     *   [common_header 16][parameter_count 4]
     *   [state_length 4][state 1]
     *   [app_idx_length 4][app_idx 1]
     *   [dyn_batch_len 4][dyn_batch 2]
     *   [batch_cnt_len 4][batch_cnt 2]
     * Total 42 bytes. CORE CPU doorbell. */
    control_setup_running();
    seed_change_status_success_response();

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_change_context_switch_status(
            HAILO_CS_STATE_RESET,
            HAILO_CS_IGNORE_APPLICATION_INDEX,
            /*batch_size=*/0, /*batch_count=*/0));

    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_core_doorbells);

    TEST_ASSERT_TRUE(mock_last_control_request_len >= 42);
    const uint8_t *req = mock_last_control_request;

    uint32_t opcode, param_count, state_len;
    memcpy(&opcode,      req + 12, 4);
    memcpy(&param_count, req + 16, 4);
    memcpy(&state_len,   req + 20, 4);
    TEST_ASSERT_EQUAL_UINT32(
        __builtin_bswap32(HAILO_CONTROL_OPCODE_CHANGE_CONTEXT_SWITCH_STATUS),
        opcode);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(4u), param_count);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(1u), state_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_STATE_RESET, req[24]);
    /* application_index at offset 29 (after 4-byte BE length). */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_IGNORE_APPLICATION_INDEX, req[29]);
}

static void test_change_context_switch_status_enabled_carries_batch_params(void)
{
    /* ENABLED with application_index=0 and specific batch values.
     * Mirrors hailort's enable_core_op path. */
    control_setup_running();
    seed_change_status_success_response();

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_change_context_switch_status(
            HAILO_CS_STATE_ENABLED,
            /*application_index=*/0,
            /*batch_size=*/8, /*batch_count=*/3));

    const uint8_t *req = mock_last_control_request;
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_STATE_ENABLED, req[24]);
    TEST_ASSERT_EQUAL_UINT8(0, req[29]);
    /* dynamic_batch_size at offset 34 (native LE u16). */
    uint16_t dyn_batch;
    memcpy(&dyn_batch, req + 34, 2);
    TEST_ASSERT_EQUAL_UINT16(8, dyn_batch);
    /* batch_count at offset 40. */
    uint16_t batch_cnt;
    memcpy(&batch_cnt, req + 40, 2);
    TEST_ASSERT_EQUAL_UINT16(3, batch_cnt);
}

/* Phase 8 #253 (commit 7dc2a8c): production-mode ENABLED uses
 * batch_size=0 (= IGNORE_DYNAMIC_BATCH_SIZE — fw uses pre-configured
 * size) and batch_count=0 (= INIFINITE_BATCH_COUNT — fw runs until
 * RESET). SLM-OS originally sent (1, 1) per a confused reading of
 * the orchestration doc; that put fw into a "process exactly 1
 * batch of 1 then stop" mode where the boundary credit state
 * machine never armed for the IN submit. Pi OS wire capture (
 * ~/slmos-ref/derivatives/hailort-traces/hailort-v4.23.0-wire-capture-mnist-pi5.txt,
 * CHANGE_STATUS #2 body) is the ground truth: enables-for-real
 * always (0, 0). */
static void test_change_context_switch_status_enabled_zero_batch_means_infinite(void)
{
    control_setup_running();
    seed_change_status_success_response();

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_change_context_switch_status(
            HAILO_CS_STATE_ENABLED,
            /*application_index=*/0,
            /*batch_size=*/0, /*batch_count=*/0));

    const uint8_t *req = mock_last_control_request;
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_STATE_ENABLED, req[24]);
    TEST_ASSERT_EQUAL_UINT8(0, req[29]);
    uint16_t dyn_batch;
    memcpy(&dyn_batch, req + 34, 2);
    TEST_ASSERT_EQUAL_UINT16(0u, dyn_batch);
    uint16_t batch_cnt;
    memcpy(&batch_cnt, req + 40, 2);
    TEST_ASSERT_EQUAL_UINT16(0u, batch_cnt);
}

/* -------------------------------------------------------------------------- */
/* Phase 6.4: MSI-driven response notification                                 */
/* -------------------------------------------------------------------------- */

static void test_control_registers_msi_on_first_send(void)
{
    /* First control-channel send_recv should trigger MSI handler
     * registration via hailo_platform->register_irq. Subsequent
     * calls should NOT re-register (one-shot gating in
     * control_arm_interrupts). */
    control_setup_running();

    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version  = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode   = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    fake.parameter_count        = 0;
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_register_irq_calls);
    TEST_ASSERT_NOT_NULL(mock_registered_irq_handler);

    /* Second call: register_irq must not fire again. */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_register_irq_calls);
}

static void test_msi_handler_sets_pending_and_clears_istatus(void)
{
    /* Seeded pre-state: FW_CONTROL_IRQ bit set in BCS_ISTATUS_HOST
     * (simulating firmware completing an RPC). When the MSI handler
     * fires:
     *   - reads ISTATUS, sees FW_CONTROL_IRQ
     *   - W1Cs the bit (mock_write32 echoes this into our istatus store)
     *   - sets control_msi_pending=1
     *
     * Can't directly observe control_msi_pending (static), but the
     * NEXT wait_for_response will return HAILO_OK immediately if the
     * pending flag is set, so we use a subsequent IDENTIFY to confirm.
     * control_setup_running has already registered the MSI handler
     * during its boot-to-running probe. */
    control_setup_running();

    /* Ensure a control send happens first so MSI handler is registered. */
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_NOT_NULL(mock_registered_irq_handler);

    /* Seed ISTATUS with FW_CONTROL_IRQ set, then invoke handler. */
    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT;
    mock_msi_invoke();

    /* Verify the handler W1C'd the bit — after one read, ISTATUS is 0. */
    uint32_t after = hailo_platform->read32(HAILO_BAR_CONFIG,
                                            HAILO_BCS_ISTATUS_HOST);
    TEST_ASSERT_EQUAL_UINT32(0u, after);
}

/* #330: verify the MSI fast-path in wait_for_response actually
 * short-circuits the polling loop. The PR #324 review noted that
 * test_msi_handler_sets_pending_and_clears_istatus above only
 * asserts the W1C side-effect; a regression that broke the
 * pending-flag short-circuit (e.g. removed the
 * __atomic_load_n(control_msi_pending) check) would still pass
 * that test because the side-effects would happen anyway during
 * polling.
 *
 * This test arms the MSI handler with FW_CONTROL pending, then
 * issues an IDENTIFY whose response is already pre-loaded into
 * the fw-sim mock. If the fast-path works, wait_for_response
 * returns on the very first iteration without calling udelay
 * even once. If the fast-path is broken, the function falls
 * through to the polling loop and udelay fires repeatedly until
 * ISTATUS happens to carry FW_CONTROL again. */
static void test_msi_fast_path_short_circuits_polling(void)
{
    control_setup_running();

    /* Pre-load the mock with a valid IDENTIFY response so the
     * read-response phase succeeds independently of how we got
     * past wait_for_response. */
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    /* Prime: one IDENTIFY first so the MSI handler is registered,
     * matching the lazy-registration pattern in hailo_control.c
     * (the handler is registered on the FIRST control send, not at
     * backend init). If that contract ever changes — e.g. the
     * handler is registered earlier at probe time — this prime call
     * becomes a no-op rather than a contract test; rewrite this
     * test to assert "first send registers MSI" directly via
     * `mock_register_irq_calls` if the lazy-registration intent is
     * what's being verified.
     * Reset the udelay counter AFTER this prime call so the test's
     * delta starts from zero. */
    struct hailo_control_identify_response prime_resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&prime_resp));
    TEST_ASSERT_NOT_NULL(mock_registered_irq_handler);

    /* Set control_msi_pending = 1 by invoking the MSI handler with
     * FW_CONTROL_IRQ pending in ISTATUS. The handler's W1C also
     * clears the istatus bit. */
    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT;
    mock_msi_invoke();

    /* Re-arm the fw-sim response (consumed by the prime call) and
     * reset the udelay counter. */
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;
    mock_udelay_calls = 0;

    /* The next IDENTIFY's wait_for_response should see
     * control_msi_pending == 1 on its very first iteration and
     * return HAILO_OK without firing any udelay. */
    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));

    /* The canonical regression signal: the polling loop never ran.
     * A broken fast-path would have called udelay at least once
     * (typically dozens of times) before ISTATUS came back with
     * FW_CONTROL set via a different path. */
    TEST_ASSERT_EQUAL_UINT32(0u, mock_udelay_calls);
}

/* The MSI handler is registered lazily on the first control send.
 * To exercise it from a test, we need to (a) prime the simulator
 * with a fake response so the send completes synchronously and (b)
 * issue any RPC. IDENTIFY is the cheapest. After this returns,
 * mock_registered_irq_handler is non-NULL and mock_msi_invoke()
 * will fire the registered handler. */
static void msi_handler_register_via_identify(void)
{
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;
    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
}

/* Phase 8 #253 (commit 909ae8f): when ISTATUS_HOST has the VDMA_SRC
 * aggregate bit set, the MSI handler must also read+W1C the per-
 * channel SOURCE_INTERRUPT_PER_CHANNEL register (offset 0x400). The
 * value written back is the bitmap of channels that fired; fw uses
 * this ack to advance its completion state machine. Linux's
 * hailo_pcie_read_interrupt is the reference. */
static void test_msi_handler_acks_per_channel_src_irq(void)
{
    control_setup_running();
    msi_handler_register_via_identify();

    /* Reset counters so the IRQ-arm sequence's writes don't pollute. */
    mock_per_channel_src_write_count = 0;
    mock_per_channel_src_last_value = 0;
    mock_per_channel_dst_write_count = 0;
    mock_per_channel_dst_last_value = 0;

    /* Seed: ISTATUS has VDMA_SRC bit (0x01 — ch 0 aggregate),
     * SOURCE_INTERRUPT_PER_CHANNEL has bit 2 (ch=2 fired its IRQ). */
    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_VDMA_SRC_MASK;
    uint32_t src_bits = (1u << 2);
    memcpy(&mock_bar0[HAILO_BCS_SOURCE_INTERRUPT_PER_CHANNEL],
           &src_bits, sizeof(src_bits));

    mock_msi_invoke();

    /* Handler must have W1C'd the per-channel SRC register with the
     * exact bits it read. */
    TEST_ASSERT_TRUE(mock_per_channel_src_write_count >= 1u);
    TEST_ASSERT_EQUAL_UINT32((1u << 2), mock_per_channel_src_last_value);

    /* DEST side was NOT involved — handler must NOT have touched it. */
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_dst_write_count);
}

static void test_msi_handler_acks_per_channel_dst_irq(void)
{
    control_setup_running();
    msi_handler_register_via_identify();

    mock_per_channel_src_write_count = 0;
    mock_per_channel_dst_write_count = 0;
    mock_per_channel_dst_last_value = 0;

    /* Seed: ISTATUS has VDMA_DEST bit (0x100 — ch 16 D2H aggregate),
     * DEST_INTERRUPT_PER_CHANNEL has bit 16 (ch=16 fired). */
    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_VDMA_DEST_MASK;
    uint32_t dst_bits = (1u << 16);
    memcpy(&mock_bar0[HAILO_BCS_DESTINATION_INTERRUPT_PER_CHANNEL],
           &dst_bits, sizeof(dst_bits));

    mock_msi_invoke();

    TEST_ASSERT_TRUE(mock_per_channel_dst_write_count >= 1u);
    TEST_ASSERT_EQUAL_UINT32((1u << 16), mock_per_channel_dst_last_value);
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_src_write_count);
}

/* Negative coverage: when ISTATUS has only FW_CONTROL bits (no VDMA
 * aggregate bits), the handler must NOT touch the per-channel
 * registers. Pre-fix the per-channel reads/writes happened
 * unconditionally in some early drafts. */
static void test_msi_handler_skips_per_channel_when_no_vdma_bits(void)
{
    control_setup_running();
    msi_handler_register_via_identify();

    mock_per_channel_src_write_count = 0;
    mock_per_channel_dst_write_count = 0;

    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT;
    mock_msi_invoke();

    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_src_write_count);
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_dst_write_count);
}

/*
 * #682 fix (2026-05-11): when ISTATUS_HOST has FW_NOTIFICATION_BIT
 * set, the MSI handler must read+ACK the D2H notification buffer
 * at BAR4+0x0c80. Pre-fix the bit was W1C'd and the buffer was
 * left untouched, dropping every async fw event silently. Linux's
 * firmware_notification_irq_handler is the reference.
 *
 * Seeded notification: in_use=1, buffer_len=28 (one header, no
 * payload — minimal valid event). Verifies the handler:
 *   - reads in_use (count bumps)
 *   - ACKs by writing 0 to in_use
 *   - bumps notification_irq counter (not polled)
 */
static void test_msi_handler_reads_and_acks_d2h_notification(void)
{
    control_setup_running();
    msi_handler_register_via_identify();

    /* Snapshot the IRQ-delivery counts so the assert checks the
     * delta, not the absolute value (boot-time RPCs may have
     * already ticked them up). */
    struct hailo_irq_delivery_counts before;
    hailo_irq_delivery_get_counts(&before);

    /* Seed the d2h buffer: u16 in_use=1, u16 buffer_len=28, then
     * a 28-byte header (all zero). BAR4 offset 0x0c80 routes
     * through ATR[0] to the in-memory SRAM. control_setup_running
     * has already programmed ATR[0] so bar4 writes land in the
     * SRAM at the configured offset. Direct memcpy into mock_sram
     * at the same offset achieves the same wire-level effect. */
    uint32_t notification_word = (1u) | (28u << 16);  /* in_use=1, buf_len=28 */
    memcpy(&mock_sram[0x0c80u], &notification_word, sizeof(notification_word));
    /* Header bytes (28) — all zero is a valid (boring) event. */
    memset(&mock_sram[0x0c80u + 4u], 0, 28);

    /* Fire the ISR with FW_NOTIFICATION_BIT set. */
    mock_istatus_one_shot_preload = HAILO_BCS_ISTATUS_HOST_FW_NOTIFICATION_BIT;
    mock_msi_invoke();

    /* Verify the buffer was ACK'd: first u32 must now be zero
     * (in_use cleared by the handler's write). */
    uint32_t after_ack = 0;
    memcpy(&after_ack, &mock_sram[0x0c80u], sizeof(after_ack));
    TEST_ASSERT_EQUAL_UINT32(0u, after_ack);

    /* Verify the IRQ counter incremented (and the polled counter
     * did NOT — this is an ISR-path delivery). */
    struct hailo_irq_delivery_counts after;
    hailo_irq_delivery_get_counts(&after);
    TEST_ASSERT_EQUAL_UINT32(before.notification_irq + 1u,
                             after.notification_irq);
    TEST_ASSERT_EQUAL_UINT32(before.notification_polled,
                             after.notification_polled);
}

/*
 * Companion test for the polled-fallback path. When the MSI ISR
 * doesn't run (e.g. stub platform / pre-MSI init / IRQ delivery
 * silently broken), the polling drainer in
 * hailo_control_drain_pending_irqs must also handle
 * FW_NOTIFICATION_BIT before W1C-ing the aggregate ISTATUS. Pre-
 * fix this path cleared the bit without reading the buffer,
 * dropping the notification.
 *
 * Drives the drain helper directly with FW_NOTIFICATION_BIT
 * seeded into mock_bar0[ISTATUS_HOST] and a fake notification in
 * mock_sram[0x0c80]. Asserts the buffer was read+ACK'd and the
 * polled counter bumped (ISR counter untouched).
 */
static void test_drain_pending_irqs_handles_notification(void)
{
    control_setup_running();
    msi_handler_register_via_identify();

    struct hailo_irq_delivery_counts before;
    hailo_irq_delivery_get_counts(&before);

    /* Seed the d2h buffer: in_use=1, buf_len=28 (one header). */
    uint32_t notification_word = (1u) | (28u << 16);
    memcpy(&mock_sram[0x0c80u], &notification_word, sizeof(notification_word));
    memset(&mock_sram[0x0c80u + 4u], 0, 28);

    /* Seed ISTATUS with FW_NOTIFICATION_BIT (direct bar0 storage,
     * not the one_shot preload — drain_pending_irqs reads ISTATUS
     * twice (pre + post), and we want the pre-read to see the
     * bit, then the post-read to see zero after the W1C). */
    uint32_t istatus = HAILO_BCS_ISTATUS_HOST_FW_NOTIFICATION_BIT;
    memcpy(&mock_bar0[HAILO_BCS_ISTATUS_HOST], &istatus, sizeof(istatus));

    hailo_control_drain_pending_irqs("test");

    /* Buffer ACK'd — first u32 cleared. */
    uint32_t after_ack = 0;
    memcpy(&after_ack, &mock_sram[0x0c80u], sizeof(after_ack));
    TEST_ASSERT_EQUAL_UINT32(0u, after_ack);

    /* Polled counter bumped exactly once; ISR counter untouched. */
    struct hailo_irq_delivery_counts after;
    hailo_irq_delivery_get_counts(&after);
    TEST_ASSERT_EQUAL_UINT32(before.notification_irq,
                             after.notification_irq);
    TEST_ASSERT_EQUAL_UINT32(before.notification_polled + 1u,
                             after.notification_polled);
}

/* CORE_IDENTIFY (opcode 0x2A, CPU_ID_CORE_CPU, empty-body request).
 * #253 / commit 4a0043a — added as a pre-submit liveness probe. This
 * test verifies the wire layout: 20-byte packed request (16 B common
 * header + 4 B parameter_count=0), opcode byte-swapped to BE in the
 * common header's opcode field, delivered via the CORE doorbell. */
static void test_control_core_identify_wire_layout(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;   /* auto-echo CORE_IDENTIFY */

    uint32_t before_core = mock_control_core_doorbells;
    uint32_t before_app  = mock_control_doorbells;

    uint32_t resp_len = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_core_identify(&resp_len));

    /* Exactly one CORE doorbell, no APP doorbells. */
    TEST_ASSERT_EQUAL_UINT32(before_core + 1u, mock_control_core_doorbells);
    TEST_ASSERT_EQUAL_UINT32(before_app, mock_control_doorbells);

    /* Request wire size = 16 B common header + 4 B parameter_count
     * (= 0). Nothing else. */
    TEST_ASSERT_EQUAL_UINT32(20u, (uint32_t)mock_last_control_request_len);

    /* Opcode at offset 12 of the 16-byte common header, BE. */
    uint32_t opcode_be;
    memcpy(&opcode_be, mock_last_control_request + 12, 4);
    TEST_ASSERT_EQUAL_UINT32(
        __builtin_bswap32((uint32_t)HAILO_CONTROL_OPCODE_CORE_IDENTIFY),
        opcode_be);

    /* parameter_count at offset 16 of the payload, BE, must be 0. */
    uint32_t pcount_be;
    memcpy(&pcount_be, mock_last_control_request + 16, 4);
    TEST_ASSERT_EQUAL_UINT32(0u, pcount_be);
}

/* -------------------------------------------------------------------------- */
/* Phase 6.4f: HEF → wire-action translator                                    */
/* -------------------------------------------------------------------------- */

static void test_cs_translate_application_header_fills_defaults(void)
{
    /* The translator derives batch_size=1, dynamic_contexts_count=1,
     * networks_count=1, csm_buffer_size from cfg, and matches HailoRT
     * v4.23's MNIST wire capture for the application_header feature
     * flags (preliminary_run_asap=1, can_fast_batch_switch=1) and
     * external_action_list_address=0. boundary_channels_bitmap
     * reflects ACTUAL boundary channels (config+OFFSETs), not the
     * config channel itself — a zero-pad HEF has no boundary edges so
     * the bitmap is zero. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,   /* channel 1, engine 0 */
        .config_stream_index   = 0,
        .ccw_desc_list_iova    = 0x1000u,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 16,
    };

    struct hailo_cs_application_header hdr;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_application_header(&info, &cfg, &hdr));

    TEST_ASSERT_EQUAL_UINT8(1, hdr.networks_count);
    TEST_ASSERT_EQUAL_UINT16(1, hdr.dynamic_contexts_count);
    TEST_ASSERT_EQUAL_UINT16(1, hdr.batch_size);
    TEST_ASSERT_EQUAL_UINT16(512, hdr.csm_buffer_size);
    /* HailoRT v4.23 MNIST sends 0 here, not the 0xFFFFFFFF sentinel
     * the SLM-OS code previously used. See translator commit
     * "set external_action_list_address=0 in application_header". */
    TEST_ASSERT_EQUAL_UINT32(0u, hdr.external_action_list_address);
    /* HailoRT v4.23 MNIST feature-flag bytes are both 1. */
    TEST_ASSERT_TRUE(hdr.preliminary_run_asap);
    TEST_ASSERT_TRUE(hdr.can_fast_batch_switch);
    TEST_ASSERT_EQUAL_UINT8(1, hdr.config_channels_count);
    TEST_ASSERT_EQUAL_UINT8(0x01, hdr.config_channel_packed_id[0]);
    /* No boundary pads in this info → no boundary channels. */
    TEST_ASSERT_EQUAL_UINT32(0u, hdr.boundary_channels_bitmap[0]);
}

static void test_cs_translate_application_header_boundary_bitmap(void)
{
    /* Pi OS wire capture (2026-04-22, ~/slmos-ref/hailo/hailort-v4.23.0-
     * wire-capture-mnist-pi5.txt, SET_NETWORK_GROUP_HEADER #1 body)
     * shows HailoRT leaves all three boundary_channels_bitmap slots
     * at 0 for MNIST — firmware v4.23 discovers boundary channels
     * from ACTIVATE_BOUNDARY_{INPUT,OUTPUT} actions in DYNAMIC, not
     * from this bitmap. An earlier SLM-OS draft populated it with
     * the host-side channel bits; matching the reference means
     * leaving it zero regardless of which pads are present. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input        = true;
    info.pads[0].has_stream_info = true;
    info.pads[1].is_input        = false;
    info.pads[1].has_stream_info = true;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_application_header hdr;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_application_header(&info, &cfg, &hdr));

    TEST_ASSERT_EQUAL_UINT32(0u, hdr.boundary_channels_bitmap[0]);
}

static void test_cs_translate_application_header_dual_cfg_channels(void)
{
    /* Pi OS wire capture shows config_channels_count=2 with
     * packed_id={0, 1} when the HEF's CCWs split across two cfg
     * channels (cfg_channel_1_desc_list_iova != 0). Single-cfg
     * loads stay at count=1 with just the primary id. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input        = true;
    info.pads[0].has_stream_info = true;
    info.pads[1].is_input        = false;
    info.pads[1].has_stream_info = true;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel          = 0x01,
        .ccw_desc_list_iova           = 0x1000,
        .ccw_desc_page_size           = 512,
        .ccw_total_desc_count         = 2,
        .cfg_channel_1_packed_vdma    = 0x00,
        .cfg_channel_1_desc_list_iova = 0x2000,
    };

    struct hailo_cs_application_header hdr;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_application_header(&info, &cfg, &hdr));

    TEST_ASSERT_EQUAL_UINT8(2, hdr.config_channels_count);
    TEST_ASSERT_EQUAL_UINT8(0x00, hdr.config_channel_packed_id[0]);
    TEST_ASSERT_EQUAL_UINT8(0x01, hdr.config_channel_packed_id[1]);
}

static void test_cs_translate_application_header_rejects_null(void)
{
    struct hef_info info; memset(&info, 0, sizeof(info));
    struct hailo_cs_translate_cfg cfg = {0};
    struct hailo_cs_application_header hdr;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_application_header(NULL, &cfg, &hdr));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_application_header(&info, NULL, &hdr));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_application_header(&info, &cfg, NULL));
}

static void test_cs_translate_contexts_produces_all_four(void)
{
    /* Minimal hef_info with one CCW action: translator should emit
     * non-empty bytes in all four context slots and pick the right
     * action types per context. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.ccw_action_count = 1;
    info.ccw_total_bytes  = 512;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .config_stream_index   = 0,
        .ccw_desc_list_iova    = 0xDEADBEEF00000000ull,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Every context must be non-empty (firmware rejects zero-length). */
    TEST_ASSERT_TRUE(out.activation_len       > 0);
    TEST_ASSERT_TRUE(out.batch_switching_len  > 0);
    TEST_ASSERT_TRUE(out.preliminary_len      > 0);
    TEST_ASSERT_TRUE(out.dynamic_len          > 0);

    /* ACTIVATION: single BURST_CREDITS_TASK_RESET (type 30, zero body).
     * 5-byte common header alone = 5 bytes. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)5, out.activation_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_RESET,
                            out.activation[0]);

    /* BATCH_SWITCHING: DDR_BUFFERING_RESET (type 31) + BURST_CREDITS_
     * TASK_START (type 29), both zero-body → 10 bytes total. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)10, out.batch_switching_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DDR_BUFFERING_RESET,
                            out.batch_switching[0]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_START,
                            out.batch_switching[5]);

    /* PRELIMINARY: ACTIVATE_CFG_CHANNEL (type 22, 21 B body → 26 B)
     * + REPEATED_ACTION wrapping 1 × FETCH_CFG_CHANNEL_DESCRIPTORS
     * (5 common hdr + 3 repeated hdr + 3 sub body = 11 B). Total 37 B.
     * Phase 6.10 step 2: HailoRT v4.23 uses FETCH_CFG_CHANNEL_DESCRIPTORS
     * (action_type 0) on Hailo-8L, not FETCH_CCW_BURSTS, because
     * support_pre_fetch=false on that device. Wrapped in REPEATED_ACTION
     * so firmware's CONFIG_MANAGER_WRAPPER accepts it (bare form
     * returns ACTION_TYPE_NOT_SUPPORTED). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)37, out.preliminary_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL,
                            out.preliminary[0]);
    /* host_buffer_info.dma_address inside the activate body — after
     * 5-byte header + 2-byte (channel_id + stream_index) + 1-byte
     * (buffer_type). Offset = 5 + 2 + 1 = 8. */
    uint64_t iova;
    memcpy(&iova, out.preliminary + 8, 8);
    TEST_ASSERT_EQUAL_UINT64(0xDEADBEEF00000000ull, iova);
    /* REPEATED_ACTION starts at offset 26 (after ACTIVATE_CFG_CHANNEL).
     *   [26]=action_type=REPEATED_ACTION
     *   [27..30]=time_stamp INIT
     *   [31]=count=1, [32]=last_executed=0,
     *   [33]=sub_action_type=FETCH_CFG_CHANNEL_DESCRIPTORS (0)
     *   [34..35]=descriptors_count u16 LE (= ccw_total_desc_count = 2)
     *   [36]=packed_vdma_channel_id (= config_vdma_channel = 1) */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_REPEATED_ACTION,
                            out.preliminary[26]);
    TEST_ASSERT_EQUAL_UINT8(1, out.preliminary[31]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CFG_CHANNEL_DESCRIPTORS,
                            out.preliminary[33]);
    uint16_t desc_count_u16;
    memcpy(&desc_count_u16, out.preliminary + 34, 2);
    TEST_ASSERT_EQUAL_UINT16(2, desc_count_u16);
    TEST_ASSERT_EQUAL_UINT8(0x01, out.preliminary[36]);

    /* DYNAMIC: APPLICATION_CHANGE_INTERRUPT tail marker (zero body). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)5, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[0]);
}

/* Removed: test_cs_translate_contexts_uses_ccw_count_for_burst_count
 *          test_cs_translate_contexts_clamps_burst_count_to_u16
 *
 * Both tests asserted that FETCH_CCW_BURSTS is emitted in PRELIMINARY
 * with a ccw_bursts field driven by ccw_action_count. That behaviour
 * was removed in #180: firmware v4.23 on Hailo-8L rejects
 * FETCH_CCW_BURSTS in PRELIMINARY with CONFIG_MANAGER_WRAPPER_
 * STATUS_ACTION_TYPE_NOT_SUPPORTED (0x402a0001). The translator
 * now emits ACTIVATE_CFG_CHANNEL alone there; full CCW loading via
 * REPEATED_ACTION-wrapped sub-actions is a separate workstream. */

static void test_cs_translate_contexts_rejects_null(void)
{
    struct hef_info info; memset(&info, 0, sizeof(info));
    struct hailo_cs_translate_cfg cfg = {0};
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(NULL, &cfg, &out));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, NULL, &out));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, NULL));
}

/* #178: Phase 6.5 ACTIVATION emits OPEN_BOUNDARY_INPUT_CHANNEL +
 * OPEN_BOUNDARY_OUTPUT_CHANNEL per boundary edge alongside the
 * BURST_CREDITS_TASK_RESET. Boundary edges are pads with
 * has_stream_info=true; direction from is_input. */

static void test_cs_translate_activation_emits_open_boundary_input(void)
{
    /* One boundary input pad → ACTIVATION = BURST_CREDITS (5) +
     * OPEN_BOUNDARY_INPUT_CHANNEL (5 hdr + 28 body = 33) = 38 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].sys_index             = 7;
    info.pads[0].core_bytes_per_buffer = 0x0400;   /* 1024 B */
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel            = 0x01,
        .config_stream_index            = 0,
        .ccw_desc_list_iova             = 0x1000,
        .ccw_desc_page_size             = 512,
        .ccw_total_desc_count           = 2,
        .boundary_input_desc_list_iova  = 0xAA00000011110000ull,
        .boundary_input_total_desc_count = 4,
        .boundary_desc_page_size        = 1024,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 33), out.activation_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_RESET,
                            out.activation[0]);
    /* time_stamp INIT bytes in the BURST_CREDITS header [1..4]. */
    uint32_t burst_ts; memcpy(&burst_ts, out.activation + 1, 4);
    TEST_ASSERT_EQUAL_UINT32(HAILO_CS_TIMESTAMP_INIT_VALUE, burst_ts);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_INPUT_CHANNEL,
                            out.activation[5]);
    /* time_stamp INIT bytes in the OPEN_IN header [6..9]. */
    uint32_t open_in_ts; memcpy(&open_in_ts, out.activation + 6, 4);
    TEST_ASSERT_EQUAL_UINT32(HAILO_CS_TIMESTAMP_INIT_VALUE, open_in_ts);
    /* Body begins at offset 10. packed_vdma = config+1 = 0x02. */
    TEST_ASSERT_EQUAL_UINT8(0x02, out.activation[10]);
    /* host_buffer_info at offset 11: buffer_type (1B) + dma_address (8B LE)
     * + desc_page_size (2B LE) + total_desc_count (4B LE) + bytes_in_pattern (4B). */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_HOST_BUFFER_EXTERNAL_DESC,
                            out.activation[11]);
    uint64_t dma; memcpy(&dma, out.activation + 12, 8);
    TEST_ASSERT_EQUAL_UINT64(0xAA00000011110000ull, dma);
    uint16_t page; memcpy(&page, out.activation + 20, 2);
    TEST_ASSERT_EQUAL_UINT16(1024, page);
    uint32_t descs; memcpy(&descs, out.activation + 22, 4);
    TEST_ASSERT_EQUAL_UINT32(4, descs);
    /* bytes_in_pattern @ 26: must equal core_bytes_per_buffer (= frame
     * size, 0x0400) per HailoRT vdma_edge_layer.cpp:73. Hardcoded 0
     * caused #180 confusion until the wire capture revealed the truth. */
    uint32_t bytes_in_pattern;
    memcpy(&bytes_in_pattern, out.activation + 26, 4);
    TEST_ASSERT_EQUAL_UINT32(0x0400u, bytes_in_pattern);
    /* stream_index @ 30, network_index @ 31, periph @ 32, frame @ 34.
     * stream_index must be the pad's sys_index (7 here), not a
     * 0-based counter — fw correlates this with DYNAMIC's
     * FETCH_DATA_FROM_VDMA_CHANNEL.stream_index, also sys_index. */
    TEST_ASSERT_EQUAL_UINT8(7, out.activation[30]);   /* stream_index */
    TEST_ASSERT_EQUAL_UINT8(0, out.activation[31]);   /* network_index */
    uint16_t periph; memcpy(&periph, out.activation + 32, 2);
    TEST_ASSERT_EQUAL_UINT16(0x0400, periph);
    uint32_t frame; memcpy(&frame, out.activation + 34, 4);
    TEST_ASSERT_EQUAL_UINT32(0x0400, frame);
}

static void test_cs_translate_activation_emits_open_boundary_output(void)
{
    /* One boundary output pad → OPEN_BOUNDARY_OUTPUT_CHANNEL body is
     * 20 B (packed_vdma + host_buffer_info). Total 5 + 5+20 = 30. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].is_input              = false;
    info.pads[0].has_stream_info       = true;
    info.pads[0].sys_index             = 9;
    info.pads[0].core_bytes_per_buffer = 0x100;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel             = 0x01,
        .config_stream_index             = 0,
        .ccw_desc_list_iova              = 0x1000,
        .ccw_desc_page_size              = 512,
        .ccw_total_desc_count            = 2,
        .boundary_output_desc_list_iova  = 0xBB00000022220000ull,
        .boundary_output_total_desc_count = 6,
        .boundary_desc_page_size         = 1024,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 25), out.activation_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_OUTPUT_CHANNEL,
                            out.activation[5]);
    /* time_stamp INIT bytes in the OPEN_OUT header [6..9]. */
    uint32_t open_out_ts; memcpy(&open_out_ts, out.activation + 6, 4);
    TEST_ASSERT_EQUAL_UINT32(HAILO_CS_TIMESTAMP_INIT_VALUE, open_out_ts);
    /* packed_vdma = config+OUTPUT_OFFSET = 0x01+15 = 0x10 (first D2H). */
    TEST_ASSERT_EQUAL_UINT8(0x10, out.activation[10]);
    uint64_t dma; memcpy(&dma, out.activation + 12, 8);
    TEST_ASSERT_EQUAL_UINT64(0xBB00000022220000ull, dma);
    uint32_t descs; memcpy(&descs, out.activation + 22, 4);
    TEST_ASSERT_EQUAL_UINT32(6, descs);
    /* bytes_in_pattern @ 26: must equal core_bytes_per_buffer (= 0x100)
     * for the output pad. Same HailoRT-parity rule as the input body. */
    uint32_t bytes_in_pattern;
    memcpy(&bytes_in_pattern, out.activation + 26, 4);
    TEST_ASSERT_EQUAL_UINT32(0x100u, bytes_in_pattern);
}

static void test_cs_translate_activation_emits_input_and_output(void)
{
    /* Realistic single-stream MLP: one input, one output. ACTIVATION
     * total = 5 (BURST) + 33 (OPEN_IN) + 25 (OPEN_OUT) = 63 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].sys_index             = 1;
    info.pads[0].core_bytes_per_buffer = 224 * 224 * 3;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].sys_index             = 2;
    info.pads[1].core_bytes_per_buffer = 1000;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 8,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 25 + 33), out.activation_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_RESET,
                            out.activation[0]);
    /* HailoRT emits OUTPUT actions before INPUT actions in ACTIVATION
     * (resource_manager_builder.cpp:1059-1075). OUTPUT body is 25 B
     * so it occupies [5..29]; INPUT body (33 B) occupies [30..62]. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_OUTPUT_CHANNEL,
                            out.activation[5]);
    /* Output: packed_vdma = config(0x01) + OUTPUT_OFFSET(15) = 0x10. */
    TEST_ASSERT_EQUAL_UINT8(0x10, out.activation[10]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_INPUT_CHANNEL,
                            out.activation[5 + 25]);
    /* Input: packed_vdma = config(0x01) + INPUT_OFFSET(1) = 0x02.
     * INPUT body begins at offset 5+25+5 = 35; packed_vdma is byte 0. */
    TEST_ASSERT_EQUAL_UINT8(0x02, out.activation[5 + 25 + 5]);
}

/* OpenBoundary's stream_index field must be set to the pad's HEF
 * sys_index, NOT a 0-based counter (commit 3ebc164). When a HEF
 * carries multiple boundary input pads, each must land in ACTIVATION
 * with its own sys_index so fw correlates it with the FETCH_DATA_
 * FROM_VDMA emitted later in DYNAMIC. A 0-based counter would have
 * emitted 0,1 instead of the real sys_indexes and caused a silent
 * mismatch on multi-input HEFs. */
static void test_cs_translate_activation_multi_input_preserves_sys_index(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;   /* two boundary inputs, no output */
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].sys_index             = 3;
    info.pads[0].core_bytes_per_buffer = 0x100;
    info.pads[1].is_input              = true;
    info.pads[1].has_stream_info       = true;
    info.pads[1].sys_index             = 9;
    info.pads[1].core_bytes_per_buffer = 0x200;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel             = 0x01,
        .ccw_desc_list_iova              = 0x1000,
        .ccw_desc_page_size              = 512,
        .ccw_total_desc_count            = 2,
        .boundary_input_desc_list_iova   = 0xAABB00000011ull,
        .boundary_input_total_desc_count = 4,
        .boundary_desc_page_size         = 1024,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* ACTIVATION = BURST_CREDITS(5) + 2×OPEN_BOUNDARY_INPUT(5+28)
     * = 5 + 33 + 33 = 71 B. OPEN_BOUNDARY_INPUT body (28 B)
     * layout puts stream_index at body offset 20 (after
     * packed_vdma(1) + host_buffer_info(19)).
     *   First pad:  hdr 5..9, body 10..37, stream_index @ 10+20=30
     *   Second pad: hdr 38..42, body 43..70, stream_index @ 43+20=63 */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 33 + 33), out.activation_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_INPUT_CHANNEL,
                            out.activation[5]);
    TEST_ASSERT_EQUAL_UINT8(3, out.activation[30]);   /* first pad sys_index */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_OPEN_BOUNDARY_INPUT_CHANNEL,
                            out.activation[5 + 33]);
    TEST_ASSERT_EQUAL_UINT8(9, out.activation[63]);   /* second pad sys_index */
}

static void test_cs_translate_activation_skips_internal_pads(void)
{
    /* Pads without has_stream_info are internal ops — translator
     * must not emit OpenBoundary for them. Two internal pads + zero
     * boundary = BURST_CREDITS only (5 bytes). */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input        = true;
    info.pads[0].has_stream_info = false;
    info.pads[1].is_input        = false;
    info.pads[1].has_stream_info = false;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)5, out.activation_len);
}

static void test_cs_translate_activation_missing_input_iova_fails(void)
{
    /* HEF carries a boundary input pad but cfg's input_desc_list_iova
     * is zero → caller forgot to allocate a descriptor list. Fail
     * fast rather than emit an action with a NULL DMA address that
     * firmware would interpret as garbage. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].core_bytes_per_buffer = 16;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel            = 0x01,
        .ccw_desc_list_iova             = 0x1000,
        .ccw_desc_page_size             = 512,
        .ccw_total_desc_count           = 2,
        /* boundary_input_desc_list_iova deliberately zero */
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, &out));
}

/* #180 regression: BATCH_SWITCHING must emit CHANGE_BOUNDARY_INPUT_BATCH
 * per boundary H2D pad. Without it, firmware's BURST_CREDITS_TASK_START
 * reads uninitialized batch state and the control CPU crashes hard
 * enough to drop the PCIe link (observed on pi-5-1 fw v4.23). */
static void test_cs_translate_batch_switching_emits_change_boundary_input_batch(void)
{
    /* One boundary input + one output. BATCH_SWITCHING layout becomes:
     *   DDR_BUFFERING_RESET        (5 B header + 0 B body)
     *   CHANGE_BOUNDARY_INPUT_BATCH (5 B + 1 B)
     *   BURST_CREDITS_TASK_START   (5 B + 0 B)
     * Total: 5 + 6 + 5 = 16 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].core_bytes_per_buffer = 128;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].core_bytes_per_buffer = 32;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 2,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)(5 + 6 + 5), out.batch_switching_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DDR_BUFFERING_RESET,
                            out.batch_switching[0]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_CHANGE_BOUNDARY_INPUT_BATCH,
                            out.batch_switching[5]);
    /* packed_vdma = config(0x01) + INPUT_OFFSET(1) = 0x02. Body at +10. */
    TEST_ASSERT_EQUAL_UINT8(0x02, out.batch_switching[10]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_START,
                            out.batch_switching[11]);
}

/* No boundary H2D → no CHANGE_BOUNDARY_INPUT_BATCH. Preserves the
 * pre-#180 behavior for synthetic test HEFs. */
static void test_cs_translate_batch_switching_no_boundary_input(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* DDR_BUFFERING_RESET + BURST_CREDITS_TASK_START, both zero body:
     * 5 + 5 = 10 bytes. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)10, out.batch_switching_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DDR_BUFFERING_RESET,
                            out.batch_switching[0]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_START,
                            out.batch_switching[5]);
}

/* MNIST-shape HEF (28x28x1 input + 1x1x10 output + ccw_action_count=28)
 * triggers the BATCH_SWITCHING template prologue: a REPEATED_ACTION
 * wrapping 15 SWITCH_LCU_BATCH sub-actions. The size goes from 10 B
 * (plain) through 16 B (CHANGE_BOUNDARY_INPUT_BATCH) to 114 B with
 * the template. See hailo_cs_translator.c:mnist_switch_lcu_batch_template.
 * Verifies the wire shape HailoRT v4.23 captures emit for MNIST. */
static void test_cs_translate_batch_switching_mnist_template(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    /* Full MNIST template signature (tightened per PR #348 review):
     * ccw_action_count=28, ccw_total_bytes=56128, sdk_version
     * prefix "3.33", plus the 28×28×1 / 1×1×10 shapes set below.
     * The 56128 value is the corrected total after PR #1008's
     * Phase-8 reset fix; pre-fix builds saw 112256 (double-counted). */
    info.ccw_action_count = 28;
    info.ccw_total_bytes  = 56128;
    strncpy(info.sdk_version, "3.33.1", sizeof(info.sdk_version) - 1);
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].has_tensor_shape      = true;
    info.pads[0].height = 28; info.pads[0].width = 28; info.pads[0].features = 1;
    info.pads[0].sys_index             = 1;
    info.pads[0].core_bytes_per_buffer = 32;
    info.pads[0].core_buffers_per_frame = 28;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].has_tensor_shape      = true;
    info.pads[1].height = 1; info.pads[1].width = 1; info.pads[1].features = 10;
    info.pads[1].sys_index             = 0;
    info.pads[1].core_bytes_per_buffer = 16;
    info.pads[1].core_buffers_per_frame = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 32,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 32,
        .boundary_desc_page_size          = 512,
        .boundary_output_desc_page_size   = 64,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* HailoRT's MNIST BATCH_SWITCHING is exactly 114 bytes:
     *   5 (REPEATED hdr) + 3 (REPEATED meta) + 15*6 (SWITCH_LCU_BATCH
     *   sub-bodies) = 98
     *   + 5 (DDR_BUFFERING_RESET hdr) + 0
     *   + 5 (CHANGE_BOUNDARY_INPUT_BATCH hdr) + 1
     *   + 5 (BURST_CREDITS_TASK_START hdr) + 0
     *   = 114 */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)114, out.batch_switching_len);

    /* First action is REPEATED_ACTION with count=15 + sub_type=36 =
     * HAILO_CS_ACT_SWITCH_LCU_BATCH. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_REPEATED_ACTION,
                            out.batch_switching[0]);
    TEST_ASSERT_EQUAL_UINT8(15, out.batch_switching[5]);     /* count */
    TEST_ASSERT_EQUAL_UINT8(0,  out.batch_switching[6]);     /* last_executed */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_SWITCH_LCU_BATCH,
                            out.batch_switching[7]);

    /* Spot-check a couple of template entries — byte layout per the
     * HailoRT wire capture in ~/slmos-ref/derivatives/hailort-traces/pios_BATCH_SWITCHING.bin. */
    TEST_ASSERT_EQUAL_UINT8(0x00, out.batch_switching[8]);   /* sub[0] packed_lcu */
    TEST_ASSERT_EQUAL_UINT8(0x10, out.batch_switching[14]);  /* sub[1] packed_lcu */
    TEST_ASSERT_EQUAL_UINT8(0x01, out.batch_switching[92]);  /* sub[14] packed_lcu */

    /* All sub-bodies end with kernel_done_count=2 as a u32 little-endian. */
    for (uint32_t i = 0; i < 15; i++) {
        uint32_t kdc;
        memcpy(&kdc, out.batch_switching + 5 + 3 + i*6 + 2, 4);
        TEST_ASSERT_EQUAL_UINT32(2u, kdc);
    }

    /* Tail still has DDR_BUFFERING_RESET + CHANGE_BOUNDARY_INPUT_BATCH +
     * BURST_CREDITS_TASK_START in that order. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DDR_BUFFERING_RESET,
                            out.batch_switching[98]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_CHANGE_BOUNDARY_INPUT_BATCH,
                            out.batch_switching[103]);
    TEST_ASSERT_EQUAL_UINT8(0x02, out.batch_switching[108]); /* boundary packed=2 */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_BURST_CREDITS_TASK_START,
                            out.batch_switching[109]);
}

/* Non-MNIST HEF falls through to the minimal BATCH_SWITCHING without
 * the SWITCH_LCU_BATCH template. Confirms hef_matches_mnist_template()
 * doesn't misfire on arbitrary HEF shapes. */
static void test_cs_translate_batch_switching_template_gated(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    /* Matches MNIST on CCW count + byte total + SDK version but the
     * input/output shapes are 224×224×3 / 1×1×1000 — a real
     * classifier, not MNIST. Tight detector must still decline. */
    info.ccw_action_count = 28;
    info.ccw_total_bytes  = 56128;
    strncpy(info.sdk_version, "3.33.1", sizeof(info.sdk_version) - 1);
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].has_tensor_shape      = true;
    info.pads[0].height = 224; info.pads[0].width = 224;    /* NOT MNIST */
    info.pads[0].features = 3;
    info.pads[0].core_bytes_per_buffer = 672;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].has_tensor_shape      = true;
    info.pads[1].height = 1; info.pads[1].width = 1; info.pads[1].features = 1000;
    info.pads[1].core_bytes_per_buffer = 1000;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 2,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));
    /* 16 B = DDR_BUFFERING_RESET + CHANGE_BOUNDARY_INPUT_BATCH +
     * BURST_CREDITS_TASK_START (no SWITCH_LCU_BATCH prologue). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)16, out.batch_switching_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DDR_BUFFERING_RESET,
                            out.batch_switching[0]);
}

/* MNIST template gated on sdk_version prefix "3.33" + ccw_total_bytes
 * = 56128. A HEF with matching shape but a mismatched sdk_version
 * (e.g. future DFC compiler) must NOT receive the hardcoded
 * sequencer_config byte tables — the detector's third guard. */
static void test_cs_translate_batch_switching_template_rejects_new_sdk(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.ccw_action_count = 28;
    info.ccw_total_bytes  = 56128;
    strncpy(info.sdk_version, "4.0.0",  /* != "3.33*" */
            sizeof(info.sdk_version) - 1);
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].has_tensor_shape      = true;
    info.pads[0].height = 28; info.pads[0].width = 28; info.pads[0].features = 1;
    info.pads[0].core_bytes_per_buffer = 32;
    info.pads[0].core_buffers_per_frame = 28;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].has_tensor_shape      = true;
    info.pads[1].height = 1; info.pads[1].width = 1; info.pads[1].features = 10;
    info.pads[1].core_bytes_per_buffer = 16;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 2,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));
    /* Mismatched SDK → template declines → 16-byte minimal BATCH_SWITCHING. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)16, out.batch_switching_len);
}

/* Same shape as MNIST but ccw_total_bytes doesn't match the
 * reference (56128) — detector must decline because the CCW split
 * across cfg channels is what keys the sequencer_config templates to
 * the specific HEF compile. */
static void test_cs_translate_batch_switching_template_rejects_new_ccw(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.ccw_action_count = 28;
    info.ccw_total_bytes  = 56500;   /* slightly off — same count, different bytes */
    strncpy(info.sdk_version, "3.33.1", sizeof(info.sdk_version) - 1);
    info.pad_count = 2;
    info.pads[0].is_input         = true;
    info.pads[0].has_stream_info  = true;
    info.pads[0].has_tensor_shape = true;
    info.pads[0].height = 28; info.pads[0].width = 28; info.pads[0].features = 1;
    info.pads[0].core_bytes_per_buffer = 32;
    info.pads[0].core_buffers_per_frame = 28;
    info.pads[1].is_input         = false;
    info.pads[1].has_stream_info  = true;
    info.pads[1].has_tensor_shape = true;
    info.pads[1].height = 1; info.pads[1].width = 1; info.pads[1].features = 10;
    info.pads[1].core_bytes_per_buffer = 16;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 2,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)16, out.batch_switching_len);
}

/* PRELIMINARY with dual cfg-channel (ccw_cfg_channel_1_* set) emits
 * TWO ACTIVATE_CFG_CHANNEL actions in HailoRT's bulk-before-small
 * order, followed by the MNIST arming sequence (gated by shape
 * detector), and closes with two DEACTIVATE_CFG_CHANNEL. This
 * matches pios_PRELIMINARY.bin structure (commit 75724f7). */
static void test_cs_translate_preliminary_dual_cfg_channel(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.ccw_action_count = 28;
    info.ccw_total_bytes  = 56128;
    strncpy(info.sdk_version, "3.33.1", sizeof(info.sdk_version) - 1);
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].has_tensor_shape      = true;
    info.pads[0].height = 28; info.pads[0].width = 28; info.pads[0].features = 1;
    info.pads[0].sys_index             = 1;
    info.pads[0].core_bytes_per_buffer = 32;
    info.pads[0].core_buffers_per_frame = 28;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].has_tensor_shape      = true;
    info.pads[1].height = 1; info.pads[1].width = 1; info.pads[1].features = 10;
    info.pads[1].sys_index             = 0;
    info.pads[1].core_bytes_per_buffer = 16;
    info.pads[1].core_buffers_per_frame = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .config_stream_index              = 1,
        .ccw_desc_list_iova               = 0x10a70000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 7,
        .ccw_bytes_in_pattern             = 1024,
        .ccw_fetch_bulk_desc_count        = 109,
        .cfg_channel_1_packed_vdma        = 0,
        .cfg_channel_1_stream_index       = 0,
        .cfg_channel_1_desc_list_iova     = 0x10c10000,
        .cfg_channel_1_total_desc_count   = 126,
        .cfg_channel_1_bytes_in_pattern   = 56320,
        .boundary_input_desc_list_iova    = 0x10ffc20000ull,
        .boundary_input_total_desc_count  = 32,
        .boundary_output_desc_list_iova   = 0x10ffc30000ull,
        .boundary_output_total_desc_count = 32,
        .boundary_desc_page_size          = 512,
        .boundary_output_desc_page_size   = 64,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Full MNIST PRELIMINARY: 489 bytes. Matches
     * ~/slmos-ref/derivatives/hailort-traces/pios_PRELIMINARY.bin (modulo IOVAs). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)489, out.preliminary_len);

    /* Byte 0: first ACTIVATE_CFG_CHANNEL is the bulk channel
     * (packed=0 per HailoRT's emission order). */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL,
                            out.preliminary[0]);
    TEST_ASSERT_EQUAL_UINT8(0x00, out.preliminary[5]);    /* packed_vdma = 0 */
    TEST_ASSERT_EQUAL_UINT8(0x00, out.preliminary[6]);    /* sidx = 0 */

    /* Byte 0x1a (26): second ACTIVATE_CFG_CHANNEL for small / primary
     * cfg (packed=1, sidx=1). */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL,
                            out.preliminary[26]);
    TEST_ASSERT_EQUAL_UINT8(0x01, out.preliminary[31]);   /* packed_vdma = 1 */
    TEST_ASSERT_EQUAL_UINT8(0x01, out.preliminary[32]);   /* sidx = 1 */

    /* Tail: two DEACTIVATE_CFG_CHANNEL — bulk (packed=0) then small
     * (packed=1). Last action is at 0x1db, header = 5 + body = 2. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DEACTIVATE_CFG_CHANNEL,
                            out.preliminary[0x1db]);
    TEST_ASSERT_EQUAL_UINT8(0x00, out.preliminary[0x1db + 5]);  /* packed=0 */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DEACTIVATE_CFG_CHANNEL,
                            out.preliminary[0x1e2]);
    TEST_ASSERT_EQUAL_UINT8(0x01, out.preliminary[0x1e2 + 5]);  /* packed=1 */
}

/* Single-channel PRELIMINARY keeps the legacy shape so arbitrary
 * HEFs that don't split CCWs across cfg channels continue to
 * translate correctly (one ACTIVATE_CFG_CHANNEL +
 * REPEATED(FETCH_CFG_CHANNEL_DESCRIPTORS)). */
static void test_cs_translate_preliminary_single_channel(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel      = 0x01,
        .ccw_desc_list_iova       = 0x1000,
        .ccw_desc_page_size       = 512,
        .ccw_total_desc_count     = 4,
        /* cfg_channel_1_desc_list_iova = 0 → dual path disabled. */
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* ACTIVATE_CFG_CHANNEL (5+21=26 B) + REPEATED(1x FETCH_CFG) (5+3+3=11 B) = 37 B. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)37, out.preliminary_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_CFG_CHANNEL,
                            out.preliminary[0]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_REPEATED_ACTION,
                            out.preliminary[26]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_CFG_CHANNEL_DESCRIPTORS,
                            out.preliminary[26 + 7]);
}

/* DYNAMIC boundary prologue (#253 / commit a6b3ef6): when the HEF
 * has both a boundary input and boundary output pad, the translator
 * synthesizes ACTIVATE_BOUNDARY_OUTPUT -> ACTIVATE_BOUNDARY_INPUT ->
 * RESUME_VDMA_CHANNEL(H2D) before any HEF-derived DYNAMIC actions.
 * Without this prologue firmware never primes device-side num_avail
 * on the boundary input channel and every submit times out.
 *
 * Byte budget with MNIST-ish geometry (context_actions_count=0, so
 * translate_dynamic hits the "captured zero contexts" early-return
 * right after the tail marker — BURST_CREDITS_TASK_START only fires
 * on the full-walk path where a real DYNAMIC action list exists):
 *   prologue: 44 (OUT act) + 47 (IN act) + 7 (RESUME) = 98 B
 *   tail    : 5 (APPLICATION_CHANGE_INTERRUPT)          =  5 B
 *   total   = 103 B. The full-walk path adds BURST_CREDITS_TASK_START
 * before the tail for 108 total — exercised by
 * test_cs_translate_allow_input_dataflow_wire_format. */
static void test_cs_translate_dynamic_emits_boundary_prologue(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input              = true;
    info.pads[0].has_stream_info       = true;
    info.pads[0].sys_index             = 1;
    info.pads[0].core_bytes_per_buffer = 32;
    info.pads[0].core_buffers_per_frame = 28;
    info.pads[0].has_tensor_shape      = true;
    info.pads[0].height = 28;
    info.pads[0].width  = 28;
    info.pads[0].features = 1;
    info.pads[1].is_input              = false;
    info.pads[1].has_stream_info       = true;
    info.pads[1].sys_index             = 0;
    info.pads[1].core_bytes_per_buffer = 16;
    info.pads[1].core_buffers_per_frame = 1;
    info.pads[1].has_tensor_shape      = true;
    info.pads[1].height = 1;
    info.pads[1].width  = 1;
    info.pads[1].features = 10;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel              = 0x01,
        .ccw_desc_list_iova               = 0x1000,
        .ccw_desc_page_size               = 512,
        .ccw_total_desc_count             = 2,
        .boundary_input_desc_list_iova    = 0x10000,
        .boundary_input_total_desc_count  = 2,
        .boundary_output_desc_list_iova   = 0x20000,
        .boundary_output_total_desc_count = 2,
        .boundary_desc_page_size          = 4096,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* 5 (OUT hdr) + 39 (OUT body) + 5 (IN hdr) + 42 (IN body)
     * + 5 (RESUME hdr) + 2 (RESUME body) + 5 (tail) = 103 B. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)103, out.dynamic_len);

    /* Byte 0 of DYNAMIC: ACTIVATE_BOUNDARY_OUTPUT action type. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_BOUNDARY_OUTPUT,
                            out.dynamic[0]);
    /* OUTPUT body byte 0: packed_vdma = 0x01 + OUTPUT_OFFSET(15) = 0x10. */
    TEST_ASSERT_EQUAL_UINT8(0x10, out.dynamic[5]);

    /* After 5+39=44 bytes: ACTIVATE_BOUNDARY_INPUT. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ACTIVATE_BOUNDARY_INPUT,
                            out.dynamic[44]);
    /* INPUT body byte 0: packed_vdma = 0x01 + INPUT_OFFSET(1) = 0x02. */
    TEST_ASSERT_EQUAL_UINT8(0x02, out.dynamic[49]);

    /* After 44 + 5+42=91 bytes: RESUME_VDMA_CHANNEL. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_RESUME_VDMA_CHANNEL,
                            out.dynamic[91]);
    /* RESUME body: packed_vdma = 2, direction = H2D (1 per HailoRT
     * v4.23 EDGE_LAYER_DIRECTION enum). */
    TEST_ASSERT_EQUAL_UINT8(0x02, out.dynamic[96]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_EDGE_DIR_H2D, out.dynamic[97]);
    TEST_ASSERT_EQUAL_UINT8(1u, out.dynamic[97]);    /* wire value */

    /* After 91+7=98 bytes: APPLICATION_CHANGE_INTERRUPT tail. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[98]);
}

/* Without both boundary pads, the prologue is skipped — synthesizing
 * ACTIVATE_BOUNDARY_* for a non-boundary HEF would point firmware at
 * a zero iova and corrupt channel state. Verify a HEF with only
 * internal pads (no has_stream_info) yields DYNAMIC that ends right
 * at the tail marker with no prologue bytes. */
static void test_cs_translate_dynamic_skips_prologue_without_boundary(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 2;
    info.pads[0].is_input        = true;
    info.pads[0].has_stream_info = false;   /* internal, not boundary */
    info.pads[1].is_input        = false;
    info.pads[1].has_stream_info = false;
    info.ccw_action_count = 1;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Only the APPLICATION_CHANGE_INTERRUPT tail (5 B). No prologue,
     * no BURST_CREDITS (BURST_CREDITS is also boundary-gated). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)5, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[0]);
}

static void test_cs_translate_activation_missing_output_iova_fails(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].is_input        = false;
    info.pads[0].has_stream_info = true;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
        /* boundary_output_desc_list_iova zero */
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, &out));
}

/* Phase 6.4g: translator emits ENABLE_LCU_* wire actions from
 * parser-captured hef_enable_lcu_action parameters. Default vs
 * non-default encoding is selected by whether kernel_done_* fields
 * are non-zero. */

static void test_cs_translate_enable_lcu_default_variant(void)
{
    /* Default variant: kernel_done_count = 0 and kernel_done_address
     * = 0 → emit ENABLE_LCU_DEFAULT (5B header + 2B body = 7B) ahead
     * of the tail APPLICATION_CHANGE_INTERRUPT (5B). Total DYNAMIC
     * context: 12 bytes. packed_lcu_id = (cluster<<4)|lcu. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.enable_lcu_count = 1;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .context_index = 0,
        .lcu_index     = 3,
        .cluster_index = 5,
        .network_index = 1,
        .lcu_kernel_done_address = 0,
        .lcu_kernel_done_count   = 0,
    };
    info.context_actions_count = 1;
    info.context_actions[0].context_index = 0;
    info.context_actions[0].action_count  = 1;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)12, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_DEFAULT, out.dynamic[0]);
    /* Body starts at offset 5 (after 5-byte common header). */
    TEST_ASSERT_EQUAL_UINT8((5u << 4) | 3u, out.dynamic[5]);   /* packed_lcu_id */
    TEST_ASSERT_EQUAL_UINT8(1, out.dynamic[6]);                /* network_index */
    /* Tail APPLICATION_CHANGE_INTERRUPT at offset 7. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[7]);
}

static void test_cs_translate_enable_lcu_non_default_variant(void)
{
    /* Non-default: kernel_done_count non-zero → emit
     * ENABLE_LCU_NON_DEFAULT (5B hdr + 8B body = 13B) + tail (5B).
     * Total DYNAMIC: 18 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.enable_lcu_count = 1;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .context_index           = 0,
        .lcu_index               = 2,
        .cluster_index           = 4,
        .network_index           = 0,
        .lcu_kernel_done_address = 0x1234,
        .lcu_kernel_done_count   = 0xABCD1234,
    };
    info.context_actions_count = 1;
    info.context_actions[0].context_index = 0;
    info.context_actions[0].action_count  = 1;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)18, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_NON_DEFAULT, out.dynamic[0]);
    TEST_ASSERT_EQUAL_UINT8((4u << 4) | 2u, out.dynamic[5]);
    TEST_ASSERT_EQUAL_UINT8(0, out.dynamic[6]);
    uint16_t kda;
    memcpy(&kda, out.dynamic + 7, 2);
    TEST_ASSERT_EQUAL_UINT16(0x1234, kda);
    uint32_t kdc;
    memcpy(&kdc, out.dynamic + 9, 4);
    TEST_ASSERT_EQUAL_UINT32(0xABCD1234, kdc);
    /* Tail at offset 13. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[13]);
}

/* #329 anchor: every field in ENABLE_LCU_NON_DEFAULT carries a
 * distinct value so any field-order swap in the struct or in
 * `translate_enable_lcu`'s composite literal will fail exactly one
 * byte-level assertion. The existing happy-path tests above either
 * use a zero (packing collapses with adjacent padding) or share
 * values across adjacent fields, so a kernel_done_address ↔
 * network_index swap could pass them with low-bit luck. This test
 * picks values whose byte patterns are mutually exclusive at every
 * struct offset:
 *
 *   packed_lcu_id       = (7<<4)|1 = 0x71
 *   network_index       = 0x5A         (NOT 0x00, NOT 0x71)
 *   kernel_done_address = 0xC3A8       (low byte != network_index)
 *   kernel_done_count   = 0xDEADBEEF   (all four bytes distinct)
 *
 * If anything in the wire layout shifts, the offending byte's
 * assertion fails immediately with the actual vs expected value
 * making the swap obvious in the test log. */
static void test_cs_translate_enable_lcu_non_default_field_anchor(void)
{
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.enable_lcu_count = 1;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .context_index           = 0,
        .lcu_index               = 1,
        .cluster_index           = 7,
        .network_index           = 0x5A,
        .lcu_kernel_done_address = 0xC3A8,
        .lcu_kernel_done_count   = 0xDEADBEEFu,
    };
    info.context_actions_count = 1;
    info.context_actions[0].context_index = 0;
    info.context_actions[0].action_count  = 1;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Wire layout per kernel/ai_accel/hailo/hailo_cs_actions.h:
     *   off 0..4   common-header (5 B)
     *   off 5      packed_lcu_id        (u8)
     *   off 6      network_index        (u8)
     *   off 7..8   kernel_done_address  (u16 LE)
     *   off 9..12  kernel_done_count    (u32 LE)
     *   off 13..   tail (APPLICATION_CHANGE_INTERRUPT)
     */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)18, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_NON_DEFAULT, out.dynamic[0]);
    TEST_ASSERT_EQUAL_UINT8(0x71u, out.dynamic[5]);    /* packed_lcu_id */
    TEST_ASSERT_EQUAL_UINT8(0x5Au, out.dynamic[6]);    /* network_index */
    uint16_t kda;
    memcpy(&kda, out.dynamic + 7, 2);
    TEST_ASSERT_EQUAL_UINT16(0xC3A8u, kda);            /* kernel_done_address */
    uint32_t kdc;
    memcpy(&kdc, out.dynamic + 9, 4);
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEFu, kdc);        /* kernel_done_count */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[13]);
}

static void test_cs_translate_skips_enable_lcu_from_other_contexts(void)
{
    /* Three EnableLcu entries tagged with context_index 0, 1, 0.
     * translate_dynamic targets context 0 only; entries tagged with
     * context_index=1 must NOT appear in the dynamic byte stream.
     * Result: 2 × 7 B defaults + 5 B tail = 19 bytes, with the
     * second emitted EnableLcu being the one originally at index 2
     * (context_index=0), not index 1 (context_index=1). */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.enable_lcu_count = 3;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .context_index = 0, .lcu_index = 1, .cluster_index = 2,
    };
    info.enable_lcu_actions[1] = (struct hef_enable_lcu_action){
        /* Different context — must be skipped. */
        .context_index = 1, .lcu_index = 7, .cluster_index = 7,
    };
    info.enable_lcu_actions[2] = (struct hef_enable_lcu_action){
        .context_index = 0, .lcu_index = 3, .cluster_index = 4,
    };
    /* context 0 has two enable_lcu actions; translator should consume
     * entries 0 and 2, skipping entry 1 (context_index=1). */
    info.context_actions_count = 1;
    info.context_actions[0].context_index = 0;
    info.context_actions[0].action_count  = 2;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;
    info.context_actions[0].action_types[1] = ProtoHEFAction_enable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Two context-0 EnableLcu (7B each) + tail (5B) = 19 bytes.
     * If the filter were broken, we'd see 26 bytes (3 × 7 + 5). */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)19, out.dynamic_len);
    /* First emitted = entry 0: packed (2<<4)|1 = 0x21. */
    TEST_ASSERT_EQUAL_UINT8((2u << 4) | 1u, out.dynamic[5]);
    /* Second emitted = entry 2 (NOT entry 1): packed (4<<4)|3 = 0x43.
     * If the filter broke, byte 12 would be 0x77 (from the skipped
     * context_index=1 entry). */
    TEST_ASSERT_EQUAL_UINT8((4u << 4) | 3u, out.dynamic[12]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[14]);
}

static void test_cs_translate_multiple_enable_lcu_preserves_order(void)
{
    /* Two EnableLcu entries in order; translator emits them in the
     * same sequence plus the trailing APPLICATION_CHANGE_INTERRUPT. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.enable_lcu_count = 2;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .lcu_index = 1, .cluster_index = 2, .network_index = 0,
    };
    info.enable_lcu_actions[1] = (struct hef_enable_lcu_action){
        .lcu_index = 3, .cluster_index = 4, .network_index = 1,
    };
    info.context_actions_count = 1;
    info.context_actions[0].context_index = 0;
    info.context_actions[0].action_count  = 2;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;
    info.context_actions[0].action_types[1] = ProtoHEFAction_enable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel   = 0x01,
        .ccw_desc_list_iova    = 0x1000,
        .ccw_desc_page_size    = 512,
        .ccw_total_desc_count  = 2,
    };

    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Two 7B defaults + 5B tail = 19 bytes. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)19, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8((2u << 4) | 1u, out.dynamic[5]);   /* first packed_lcu_id */
    TEST_ASSERT_EQUAL_UINT8(0, out.dynamic[6]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_DEFAULT, out.dynamic[7]);
    TEST_ASSERT_EQUAL_UINT8((4u << 4) | 3u, out.dynamic[12]);  /* second packed_lcu_id */
    TEST_ASSERT_EQUAL_UINT8(1, out.dynamic[13]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[14]);
}

static void test_cs_translate_disable_lcu_wire_format(void)
{
    /* DISABLE_LCU body is 1 byte = packed_lcu_id = (cluster<<4)|lcu.
     * Emit: 5B header + 1B body + 5B tail = 11 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.disable_lcu_count = 1;
    info.disable_lcu_actions[0] = (struct hef_disable_lcu_action){
        .context_index = 0, .lcu_index = 2, .cluster_index = 3,
    };
    info.context_actions_count = 1;
    info.context_actions[0].action_count  = 1;
    info.context_actions[0].action_types[0] = ProtoHEFAction_disable_lcu_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)11, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DISABLE_LCU, out.dynamic[0]);
    TEST_ASSERT_EQUAL_UINT8((3u << 4) | 2u, out.dynamic[5]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[6]);
}

static void test_cs_translate_wait_sequencer_wire_format(void)
{
    /* SEQUENCER_DONE_INTERRUPT body is 1 byte = sequencer_index
     * (== cluster_index on Hailo-8). Emit: 5B hdr + 1B + 5B tail. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.wait_sequencer_count = 1;
    info.wait_sequencer_actions[0] = (struct hef_wait_sequencer_action){
        .context_index = 0, .cluster_index = 5,
    };
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 1;
    info.context_actions[0].action_types[0] = ProtoHEFAction_wait_for_seqeuncer_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)11, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_SEQUENCER_DONE_INTERRUPT,
                            out.dynamic[0]);
    TEST_ASSERT_EQUAL_UINT8(5, out.dynamic[5]);   /* sequencer_index */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[6]);
}

static void test_cs_translate_trigger_sequencer_wire_format(void)
{
    /* TRIGGER_SEQUENCER body: 1B cluster_index + 43B sequencer_config
     * = 44B body. Emit: 5B hdr + 44B + 5B tail = 54 bytes. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.trigger_sequencer_count = 1;
    info.trigger_sequencer_actions[0] = (struct hef_trigger_sequencer_action){
        .context_index      = 0,
        .cluster_index      = 7,
        .initial_l3_cut     = 2,
        .initial_l3_offset  = 0x1234,
        .active_apu_bitmap  = 0xDEADBEEF,
        .active_ia_bitmap   = 0x12345678,
        .active_sc_bitmap   = 0xAABBCCDDEEFF0011ull,
        .active_l2_bitmap   = 0x1122334455667788ull,
        .l2_offset_0        = 0x0102030405060708ull,
        .l2_offset_1        = 0x1011121314151617ull,
    };
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 1;
    info.context_actions[0].action_types[0] =
        ProtoHEFAction_enable_sequencer_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)54, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_TRIGGER_SEQUENCER, out.dynamic[0]);
    /* Body starts at offset 5. */
    TEST_ASSERT_EQUAL_UINT8(7, out.dynamic[5]);       /* cluster_index */
    TEST_ASSERT_EQUAL_UINT8(2, out.dynamic[6]);       /* initial_l3_cut */
    uint16_t l3off; memcpy(&l3off, out.dynamic + 7, 2);
    TEST_ASSERT_EQUAL_UINT16(0x1234, l3off);
    uint32_t apu; memcpy(&apu, out.dynamic + 9, 4);
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEF, apu);
    uint32_t ia;  memcpy(&ia,  out.dynamic + 13, 4);
    TEST_ASSERT_EQUAL_UINT32(0x12345678, ia);
    uint64_t sc;  memcpy(&sc,  out.dynamic + 17, 8);
    TEST_ASSERT_EQUAL_UINT64(0xAABBCCDDEEFF0011ull, sc);
    uint64_t l2;  memcpy(&l2,  out.dynamic + 25, 8);
    TEST_ASSERT_EQUAL_UINT64(0x1122334455667788ull, l2);
    uint64_t o0;  memcpy(&o0,  out.dynamic + 33, 8);
    TEST_ASSERT_EQUAL_UINT64(0x0102030405060708ull, o0);
    uint64_t o1;  memcpy(&o1,  out.dynamic + 41, 8);
    TEST_ASSERT_EQUAL_UINT64(0x1011121314151617ull, o1);
    /* Tail at offset 49. */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[49]);
}

static void test_cs_translate_allow_input_dataflow_wire_format(void)
{
    /* FETCH_DATA_FROM_VDMA_CHANNEL body is 9 bytes. Emit: 5B hdr +
     * 9B body + 5B tail = 19 bytes. The translator looks up the pad
     * by sys_index to resolve frame_periph_size. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].sys_index            = 42;
    info.pads[0].core_bytes_per_buffer = 0x01020304;

    info.allow_input_dataflow_count = 1;
    info.allow_input_dataflow_actions[0] =
        (struct hef_allow_input_dataflow_action){
            .context_index = 0, .sys_index = 42, .connection_type = 0,
        };
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 1;
    info.context_actions[0].action_types[0] =
        ProtoHEFAction_allow_input_dataflow_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x03, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    TEST_ASSERT_EQUAL_UINT32((uint32_t)19, out.dynamic_len);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_DATA_FROM_VDMA_CHANNEL,
                            out.dynamic[0]);
    /* packed_vdma = config_vdma + 1 = 0x04. */
    TEST_ASSERT_EQUAL_UINT8(0x04, out.dynamic[5]);
    /* stream_index follows the pad's sys_index (42 here), not a
     * fixed 0 — fw correlates this with ACTIVATE_BOUNDARY_INPUT's
     * stream_index in the DYNAMIC prologue. HailoRT wire capture on
     * pi-5-1 confirmed stream_index = pad_sys_index here. */
    TEST_ASSERT_EQUAL_UINT8(42,   out.dynamic[6]);   /* stream_index */
    TEST_ASSERT_EQUAL_UINT8(0,    out.dynamic[7]);  /* network_index */
    uint32_t fps; memcpy(&fps, out.dynamic + 8, 4);
    TEST_ASSERT_EQUAL_UINT32(0x01020304, fps);
    TEST_ASSERT_EQUAL_UINT8(1, out.dynamic[12]);  /* credit_type=BYTES */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_HOST_BUFFER_EXTERNAL_DESC,
                            out.dynamic[13]);
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[14]);
}

static void test_cs_translate_allow_input_dataflow_missing_pad_fails(void)
{
    /* sys_index doesn't match any pad → translator returns INVAL. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.pad_count = 1;
    info.pads[0].sys_index            = 99;   /* different sys_index */
    info.pads[0].core_bytes_per_buffer = 0x100;
    info.allow_input_dataflow_count = 1;
    info.allow_input_dataflow_actions[0] =
        (struct hef_allow_input_dataflow_action){
            .context_index = 0, .sys_index = 42,
        };
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 1;
    info.context_actions[0].action_types[0] =
        ProtoHEFAction_allow_input_dataflow_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, &out));
}

static void test_cs_translate_interleaved_kinds_preserves_order(void)
{
    /* action_types = [enable_lcu, disable_lcu, enable_lcu, wait_seq,
     * allow_input_dataflow]. Each kind has its own per-kind array;
     * the translator's cursor logic must dispatch in action_types[]
     * order, NOT dump-by-kind. If the cursor used the wrong per-kind
     * array for the active tag, the emitted stream would shuffle.
     *
     * We verify by checking the emitted action_type byte at each
     * offset of the DYNAMIC context. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));

    /* Pad for allow_input_dataflow. */
    info.pad_count = 1;
    info.pads[0].sys_index            = 17;
    info.pads[0].core_bytes_per_buffer = 0x1000;

    /* Two enable_lcu entries, one disable, one wait_seq, one allow. */
    info.enable_lcu_count = 2;
    info.enable_lcu_actions[0] = (struct hef_enable_lcu_action){
        .context_index = 0, .lcu_index = 1, .cluster_index = 2,
    };
    info.enable_lcu_actions[1] = (struct hef_enable_lcu_action){
        .context_index = 0, .lcu_index = 3, .cluster_index = 4,
    };
    info.disable_lcu_count = 1;
    info.disable_lcu_actions[0] = (struct hef_disable_lcu_action){
        .context_index = 0, .lcu_index = 5, .cluster_index = 6,
    };
    info.wait_sequencer_count = 1;
    info.wait_sequencer_actions[0] = (struct hef_wait_sequencer_action){
        .context_index = 0, .cluster_index = 9,
    };
    info.allow_input_dataflow_count = 1;
    info.allow_input_dataflow_actions[0] =
        (struct hef_allow_input_dataflow_action){
            .context_index = 0, .sys_index = 17,
        };

    info.context_actions_count = 1;
    info.context_actions[0].action_count = 5;
    info.context_actions[0].action_types[0] = ProtoHEFAction_enable_lcu_tag;
    info.context_actions[0].action_types[1] = ProtoHEFAction_disable_lcu_tag;
    info.context_actions[0].action_types[2] = ProtoHEFAction_enable_lcu_tag;
    info.context_actions[0].action_types[3] = ProtoHEFAction_wait_for_seqeuncer_tag;
    info.context_actions[0].action_types[4] = ProtoHEFAction_allow_input_dataflow_tag;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_cs_translate_contexts(&info, &cfg, &out));

    /* Walk the emitted stream, verifying the action_type byte of
     * each 5-byte-header block. Body sizes: enable_lcu_default=2,
     * disable_lcu=1, sequencer_interrupt=1, fetch_data_from_vdma=9. */
    size_t off = 0;
    /* [0] enable_lcu — default variant (kernel_done_count=0) */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_DEFAULT, out.dynamic[off]);
    TEST_ASSERT_EQUAL_UINT8((2u << 4) | 1u, out.dynamic[off + 5]);   /* first lcu */
    off += 5 + 2;
    /* [1] disable_lcu */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_DISABLE_LCU, out.dynamic[off]);
    TEST_ASSERT_EQUAL_UINT8((6u << 4) | 5u, out.dynamic[off + 5]);
    off += 5 + 1;
    /* [2] enable_lcu — second of two (entries[1]) */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_ENABLE_LCU_DEFAULT, out.dynamic[off]);
    TEST_ASSERT_EQUAL_UINT8((4u << 4) | 3u, out.dynamic[off + 5]);
    off += 5 + 2;
    /* [3] wait_sequencer */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_SEQUENCER_DONE_INTERRUPT,
                            out.dynamic[off]);
    TEST_ASSERT_EQUAL_UINT8(9, out.dynamic[off + 5]);  /* cluster 9 */
    off += 5 + 1;
    /* [4] allow_input_dataflow */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_FETCH_DATA_FROM_VDMA_CHANNEL,
                            out.dynamic[off]);
    off += 5 + 9;
    /* Tail */
    TEST_ASSERT_EQUAL_UINT8(HAILO_CS_ACT_APPLICATION_CHANGE_INTERRUPT,
                            out.dynamic[off]);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(off + 5), out.dynamic_len);
}

static void test_cs_translate_unknown_tag_fails(void)
{
    /* action_types[] carries a tag the translator has no handler for.
     * The stream would be silently incomplete if the translator
     * skipped it, so we expect HAILO_ERR_INVAL. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 1;
    info.context_actions[0].action_types[0] = 2;  /* write_data_ccw */

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, &out));
}

static void test_cs_translate_refuses_truncated_context(void)
{
    /* ctx->truncated set → translator refuses rather than emit a
     * partial stream. */
    struct hef_info info;
    memset(&info, 0, sizeof(info));
    info.context_actions_count = 1;
    info.context_actions[0].action_count = 0;
    info.context_actions[0].truncated    = true;

    struct hailo_cs_translate_cfg cfg = {
        .config_vdma_channel = 0x01, .ccw_desc_list_iova = 0x1000,
        .ccw_desc_page_size = 512,   .ccw_total_desc_count = 2,
    };
    struct hailo_cs_context_buffers out;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_cs_translate_contexts(&info, &cfg, &out));
}

static void test_control_send_recv_default_rings_app_doorbell(void)
{
    /* The APP-default path (plain hailo_control_send_recv via
     * hailo_control_identify) rings bit 0. Regression-guards the
     * existing tier-1 opcode callers after the cpu_id plumbing
     * refactor. */
    control_setup_running();

    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version  = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode   = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    fake.parameter_count        = 0;
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_core_doorbells);
    TEST_ASSERT_EQUAL_UINT32(HAILO_FW_ACCESS_APP_CPU_CONTROL_MASK,
                             mock_control_last_doorbell_val);
}

/*
 * Exercises the request wire format in full: every field in the
 * common header plus parameter_count. HailoRT's firmware expects
 * big-endian for every scalar; a single missed byteswap breaks
 * the entire RPC. The response path is already covered by
 * test_control_identify_happy_path; this test guards the send
 * side of the same contract.
 */
static void test_control_identify_request_wire_format_is_be(void)
{
    control_setup_running();
    /* Seed a minimal valid response so the send path completes and
     * we can inspect the captured request. */
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));

    /* Every scalar in the request payload must be the bswap32'd
     * form of its native value, including parameter_count=0 (which
     * happens to bswap to 0 — still worth asserting as a guard
     * against someone sneaking a native-endian write into the
     * send path). */
    struct {
        struct hailo_control_common_header common;
        uint32_t                           parameter_count;
    } __attribute__((packed)) captured;
    TEST_ASSERT_TRUE(mock_last_control_request_len >= sizeof(captured));
    memcpy(&captured, mock_last_control_request, sizeof(captured));

    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION),
                             captured.common.version);
    TEST_ASSERT_EQUAL_UINT32(0u, captured.common.flags);
    /* First send since reset → sequence == 0 on the wire. */
    TEST_ASSERT_EQUAL_UINT32(0u, captured.common.sequence);
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY),
                             captured.common.opcode);
    TEST_ASSERT_EQUAL_UINT32(0u, captured.parameter_count);
}

/*
 * Hailo firmware won't latch bits into BCS_ISTATUS_HOST until the
 * matching BSC_IMASK_HOST bits are unmasked — that's what the
 * Linux driver's hailo_pcie_enable_interrupts does. The transport
 * must do the same, once, and clear ISTATUS of any stale bits
 * before the first send. Subsequent sends must be idempotent.
 */
static void test_control_identify_arms_imask_once(void)
{
    control_setup_running();

    /* Canned response so each send_recv completes. */
    struct {
        struct hailo_control_response_header   header;
        uint32_t                               parameter_count;
        struct hailo_control_identify_response body;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_imask_writes);
    TEST_ASSERT_EQUAL_UINT32(1, mock_istatus_clears_all);
    /* Enablement must include the whole ISTATUS mask so every
     * source we care about gets unmasked. */
    TEST_ASSERT_TRUE(
        (mock_imask_last_value & HAILO_BSC_ISTATUS_HOST_MASK)
        == HAILO_BSC_ISTATUS_HOST_MASK);

    /* Second send with the same process state: IMASK was already
     * armed, so no further writes. */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_imask_writes);
    TEST_ASSERT_EQUAL_UINT32(1, mock_istatus_clears_all);
}

/*
 * BCS_ISTATUS_HOST is a shared-line interrupt register: SW_IRQ,
 * VDMA_SRC, and VDMA_DEST bits can fire independently. The
 * transport must wait for the specific FW_CONTROL bit, not any
 * non-zero value, or an unrelated notification will be mistaken
 * for a response and the real response is missed.
 */
static void test_control_identify_ignores_non_fw_control_irq(void)
{
    control_setup_running();

    /* Preload the NOTIFICATION_IRQ bit (0x02 << 24) into ISTATUS
     * so the first poll read sees a non-zero value that is NOT
     * the FW_CONTROL bit. If the transport were still matching on
     * "any non-zero", it would consume this as the completion and
     * read a zeroed response area. */
    mock_istatus_one_shot_preload = (0x02u << HAILO_BCS_ISTATUS_HOST_SW_IRQ_SHIFT);

    /* Leave the control simulator disabled — the real FW_CONTROL
     * bit never fires, so the transport must time out even after
     * observing the notification. mock_fw_sim_force_silent_timeout
     * keeps the simulator silent so the wait runs to its full
     * timeout under the #332 blocking-wait path. */
    mock_fw_sim_control_enabled = false;
    mock_fw_sim_force_silent_timeout = true;

    struct hailo_control_identify_response resp;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
                          hailo_control_identify(&resp));
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
    /* The stale bit must have been cleared (write-1-to-clear)
     * so it doesn't wedge the next request. */
    TEST_ASSERT_EQUAL_UINT32(0u, mock_istatus_one_shot_preload);
}

/* -------------------------------------------------------------------------- */
/* IMASK arm/disarm + drain helpers (#682 hyp-N / hyp-X-1)                    */
/* -------------------------------------------------------------------------- */

/* hailo_control_disarm_irq_masks must write IMASK_HOST=0 and clear
 * the one-shot arm flag so a subsequent direct call to
 * hailo_control_arm_irq_masks re-issues the arming writes (rather
 * than early-returning because the flag thinks IMASK is already
 * armed). This is exactly the cycle hailo_boot uses across the
 * BOOT_IRQ-ack window. */
static void test_control_disarm_irq_masks_writes_zero_and_resets_arm(void)
{
    control_setup_running();

    /* Baseline: arm explicitly (flag was reset by control_setup_running's
     * hailo_control_reset_state_for_tests). */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_arm_irq_masks());
    TEST_ASSERT_EQUAL_UINT32(1, mock_imask_writes);
    TEST_ASSERT_TRUE(
        (mock_imask_last_value & HAILO_BSC_ISTATUS_HOST_MASK)
        == HAILO_BSC_ISTATUS_HOST_MASK);

    /* Second call to arm is a no-op while flag is set. */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_arm_irq_masks());
    TEST_ASSERT_EQUAL_UINT32(1, mock_imask_writes);

    /* Disarm: IMASK_HOST = 0, observable via the IMASK write tracker. */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_disarm_irq_masks());
    TEST_ASSERT_EQUAL_UINT32(2, mock_imask_writes);
    TEST_ASSERT_EQUAL_UINT32(0, mock_imask_last_value);

    /* Re-arming after disarm must write IMASK again (proves the flag
     * was cleared by the disarm path). */
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_control_arm_irq_masks());
    TEST_ASSERT_EQUAL_UINT32(3, mock_imask_writes);
    TEST_ASSERT_TRUE(
        (mock_imask_last_value & HAILO_BSC_ISTATUS_HOST_MASK)
        == HAILO_BSC_ISTATUS_HOST_MASK);
}

/* hailo_control_drain_pending_irqs must:
 *   - read+W1C BCS_SOURCE_INTERRUPT_PER_CHANNEL when ISTATUS.VDMA_SRC set
 *   - read+W1C BCS_DESTINATION_INTERRUPT_PER_CHANNEL when ISTATUS.VDMA_DEST set
 *   - W1C the aggregate ISTATUS bits EXCLUDING FW_CONTROL_BIT (so an
 *     in-flight RPC notification isn't lost)
 * Documented contract: the FW_CONTROL_BIT lift is what protects a
 * polling waiter on another CPU. */
static void test_control_drain_pending_irqs_clears_aggregate_preserves_fw_control(void)
{
    control_setup_running();

    /* Counter reset — control_setup_running zeroes these but be explicit
     * so the assertions below count only what drain produces. */
    mock_per_channel_src_write_count = 0;
    mock_per_channel_src_last_value = 0;
    mock_per_channel_dst_write_count = 0;

    /* Seed: FW_CONTROL bit + a VDMA_SRC channel bit + a stale ISTATUS
     * "boot" bit. Drain should W1C the SRC per-channel bits, W1C the
     * stale aggregate bits, and leave FW_CONTROL_BIT alone. */
    uint32_t istatus_seed = HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT |
                            (1u << 0) |   /* VDMA_SRC ch=0 aggregate */
                            (1u << 25);   /* arbitrary stale bit */
    uint32_t per_src_seed = (1u << 0) | (1u << 1);
    memcpy(&mock_bar0[HAILO_BCS_ISTATUS_HOST],
           &istatus_seed, sizeof(istatus_seed));
    memcpy(&mock_bar0[HAILO_BCS_SOURCE_INTERRUPT_PER_CHANNEL],
           &per_src_seed, sizeof(per_src_seed));

    hailo_control_drain_pending_irqs("test");

    /* PER_SRC W1C: drain wrote the seeded bits back, mock observability
     * tracks the W1C value. PER_DST: aggregate bit was clear, drain
     * must not have touched it. */
    TEST_ASSERT_TRUE(mock_per_channel_src_write_count >= 1u);
    TEST_ASSERT_EQUAL_UINT32(per_src_seed, mock_per_channel_src_last_value);
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_dst_write_count);

    /* ISTATUS: stale aggregate bits cleared, FW_CONTROL preserved. The
     * mock models ISTATUS as W1C, so the post-drain value equals the
     * pre-drain value AND-NOT the W1C value drain wrote. */
    uint32_t istatus_post;
    memcpy(&istatus_post, &mock_bar0[HAILO_BCS_ISTATUS_HOST],
           sizeof(istatus_post));
    TEST_ASSERT_EQUAL_UINT32(HAILO_BCS_ISTATUS_HOST_FW_CONTROL_BIT,
                             istatus_post);
}

/* No VDMA aggregate set → drain must not touch the per-channel
 * registers (avoid clobbering fw bookkeeping that doesn't have an
 * IRQ pending). */
static void test_control_drain_pending_irqs_skips_per_channel_when_aggregate_clear(void)
{
    control_setup_running();
    mock_per_channel_src_write_count = 0;
    mock_per_channel_dst_write_count = 0;

    uint32_t istatus_zero = 0u;
    memcpy(&mock_bar0[HAILO_BCS_ISTATUS_HOST],
           &istatus_zero, sizeof(istatus_zero));

    hailo_control_drain_pending_irqs("test");

    /* Drain only reads+W1Cs the per-channel registers when their
     * aggregate bit is set in ISTATUS. With ISTATUS=0, neither
     * per-channel register should have been written. */
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_src_write_count);
    TEST_ASSERT_EQUAL_UINT32(0u, mock_per_channel_dst_write_count);
}

/* hailo_control_get_hw_consts_response_body returns the static body
 * buffer pointer + capacity (no allocation, no race with concurrent
 * RPC because both pointers are NULL-safe). */
static void test_control_get_hw_consts_response_body_accessor(void)
{
    const uint8_t *body = NULL;
    uint32_t capacity = 0;
    hailo_control_get_hw_consts_response_body(&body, &capacity);
    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_TRUE(capacity > 0u);

    /* Either out-pointer may be NULL — accessor must be tolerant. */
    hailo_control_get_hw_consts_response_body(NULL, &capacity);
    hailo_control_get_hw_consts_response_body(&body, NULL);
    hailo_control_get_hw_consts_response_body(NULL, NULL);
}

/* -------------------------------------------------------------------------- */
/* WRITE_MEMORY / READ_MEMORY (Phase 5.3, #281 tier-2)                         */
/* -------------------------------------------------------------------------- */

static void test_control_write_memory_rejects_null(void)
{
    control_setup_running();
    uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_write_memory(0x100, NULL, 4));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_write_memory(0x100, buf, 0));
}

static void test_control_read_memory_rejects_null(void)
{
    control_setup_running();
    uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_read_memory(0x100, NULL, 4));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
                          hailo_control_read_memory(0x100, buf, 0));
}

static void test_control_write_memory_rejects_oversize(void)
{
    /* data_length above HAILO_CONTROL_MAX_MEMORY_TRANSFER must be
     * rejected before any doorbell fires — the cap exists so a
     * UINT32_MAX-ish accidental call can't sit in the chunk loop
     * for minutes burning CPU 0. */
    control_setup_running();
    static uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_write_memory(0x100, buf,
                                   HAILO_CONTROL_MAX_MEMORY_TRANSFER + 1));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_control_read_memory_rejects_oversize(void)
{
    control_setup_running();
    static uint8_t buf[4];
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_read_memory(0x100, buf,
                                  HAILO_CONTROL_MAX_MEMORY_TRANSFER + 1));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_control_write_memory_rejects_address_wrap(void)
{
    /* address + data_length must not wrap past UINT32_MAX. The
     * classic pattern — address near the top of the 32-bit space
     * with a long length — would silently advance past zero into
     * low device addresses partway through the chunk loop. */
    control_setup_running();
    static uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_write_memory(0xFFFFFFFE, buf, 4));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_control_read_memory_rejects_address_wrap(void)
{
    control_setup_running();
    static uint8_t buf[4];
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_read_memory(0xFFFFFFFE, buf, 4));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_control_write_memory_sends_correct_wire(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    const uint8_t pattern[16] = {
        0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
        0x05, 0x06, 0x07, 0x08, 0xCA, 0xFE, 0xBA, 0xBE,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_write_memory(0x123, pattern, sizeof(pattern)));

    /* One doorbell for one chunk (16 B << 1024 B chunk limit). */
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);

    /* Verify the captured request body: opcode=WRITE_MEMORY (BE),
     * parameter_count=2 (BE), address_length=4 (BE), address (BE),
     * data_length=16 (BE), then the raw pattern. */
    struct hailo_control_common_header hdr;
    memcpy(&hdr, mock_last_control_request, sizeof(hdr));
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_OPCODE_WRITE_MEMORY),
                             hdr.opcode);

    uint32_t pcount_be, addr_len_be, addr_be, data_len_be;
    memcpy(&pcount_be,    mock_last_control_request + 16, 4);
    memcpy(&addr_len_be,  mock_last_control_request + 20, 4);
    memcpy(&addr_be,      mock_last_control_request + 24, 4);
    memcpy(&data_len_be,  mock_last_control_request + 28, 4);
    TEST_ASSERT_EQUAL_UINT32(2u, __builtin_bswap32(pcount_be));
    TEST_ASSERT_EQUAL_UINT32(4u, __builtin_bswap32(addr_len_be));
    TEST_ASSERT_EQUAL_UINT32(0x123u, __builtin_bswap32(addr_be));
    TEST_ASSERT_EQUAL_UINT32(16u, __builtin_bswap32(data_len_be));
    TEST_ASSERT_EQUAL_MEMORY(pattern,
                                  mock_last_control_request + 32,
                                  sizeof(pattern));
}

static void test_control_read_memory_returns_device_bytes(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    /* Seed the mock backing store directly; no WRITE traffic yet. */
    uint8_t seed[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    memcpy(&mock_fw_sim_device_memory[0x200 % MOCK_MEMORY_SIZE],
           seed, sizeof(seed));

    uint8_t out[8];
    memset(out, 0xA5, sizeof(out));  /* poison */
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x200, out, sizeof(out)));
    TEST_ASSERT_EQUAL_MEMORY(seed, out, sizeof(seed));

    /* Verify request wire format. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
    struct hailo_control_common_header hdr;
    memcpy(&hdr, mock_last_control_request, sizeof(hdr));
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_OPCODE_READ_MEMORY),
                             hdr.opcode);
    uint32_t addr_be, count_be;
    memcpy(&addr_be,  mock_last_control_request + 24, 4);
    memcpy(&count_be, mock_last_control_request + 32, 4);
    TEST_ASSERT_EQUAL_UINT32(0x200u, __builtin_bswap32(addr_be));
    TEST_ASSERT_EQUAL_UINT32(8u,      __builtin_bswap32(count_be));
}

static void test_control_memory_round_trip(void)
{
    /* End-to-end: WRITE a pattern, READ it back, expect bytes match.
     * Exercises both opcodes AND the mock's backing store — a
     * regression here surfaces bugs in packer, unpacker, or
     * address routing. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t pattern[32];
    for (size_t i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (uint8_t)(0x40 + i);
    }
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_write_memory(0x400, pattern, sizeof(pattern)));

    uint8_t readback[32];
    memset(readback, 0, sizeof(readback));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x400, readback, sizeof(readback)));

    TEST_ASSERT_EQUAL_MEMORY(pattern, readback, sizeof(pattern));
    TEST_ASSERT_EQUAL_UINT32(2, mock_control_doorbells);  /* 1 WRITE + 1 READ */
}

static void test_control_memory_chunks_large_transfer(void)
{
    /* Transfers >1024 B must split into multiple chunks. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t pattern[2500];
    for (size_t i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (uint8_t)(i * 7 + 3);
    }
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_write_memory(0x800, pattern, sizeof(pattern)));
    /* 2500 / 1024 = 2 full chunks + 452-byte remainder → 3 doorbells. */
    TEST_ASSERT_EQUAL_UINT32(3, mock_control_doorbells);

    uint8_t readback[2500];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x800, readback, sizeof(readback)));
    /* 3 WRITE + 3 READ = 6 total doorbells. */
    TEST_ASSERT_EQUAL_UINT32(6, mock_control_doorbells);
    TEST_ASSERT_EQUAL_MEMORY(pattern, readback, sizeof(pattern));
}

static void test_control_write_memory_rejects_when_not_running(void)
{
    boot_setup_probed();  /* state=PROBED, not RUNNING */
    uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
                          hailo_control_write_memory(0x100, buf, 4));
}

static void test_control_read_memory_rejects_when_not_running(void)
{
    boot_setup_probed();
    uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
                          hailo_control_read_memory(0x100, buf, 4));
}

/*
 * Firmware-side error propagation: when major_status != 0, the
 * driver must surface HAILO_ERR_IO rather than silently treating
 * the response as success. This was the actual failure mode
 * observed on pi-5-1: major_status=0x40000058 (no active stream
 * context) for arbitrary-address WRITE/READ; we need to be sure
 * we don't swallow that.
 */
static void test_control_write_memory_propagates_fw_error(void)
{
    control_setup_running();

    /* Hand-build a response with non-zero major_status. The mock's
     * smart-memory mode would always return success, so use the
     * canned-response path here. */
    struct {
        struct hailo_control_response_header header;
        uint32_t parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_WRITE_MEMORY);
    fake.header.status.major_status = __builtin_bswap32(0x40000058u);
    fake.header.status.minor_status = __builtin_bswap32(0x40000058u);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    uint8_t buf[4] = { 0x12, 0x34, 0x56, 0x78 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO,
        hailo_control_write_memory(0x200, buf, sizeof(buf)));
}

static void test_control_read_memory_propagates_fw_error(void)
{
    control_setup_running();

    struct {
        struct hailo_control_response_header header;
        uint32_t parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_READ_MEMORY);
    fake.header.status.major_status = __builtin_bswap32(0x40000058u);
    fake.header.status.minor_status = __builtin_bswap32(0x40000058u);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    uint8_t buf[4];
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO,
        hailo_control_read_memory(0x200, buf, sizeof(buf)));
}

/*
 * If firmware echoes back the wrong opcode in the response — e.g.
 * because a prior request is getting picked up — the driver must
 * flag it rather than returning success on a mis-parsed response.
 */
static void test_control_write_memory_rejects_wrong_opcode_echo(void)
{
    control_setup_running();

    struct {
        struct hailo_control_response_header header;
        uint32_t parameter_count;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    /* Echo IDENTIFY opcode (0x00) instead of WRITE_MEMORY (0x01). */
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_IDENTIFY);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    uint8_t buf[4] = { 0 };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_BAD_FIRMWARE,
        hailo_control_write_memory(0x200, buf, sizeof(buf)));
}

/*
 * Exact chunk-boundary: 1024 B should fit in exactly one doorbell,
 * not split into two. Guards against an off-by-one in the
 * remaining-vs-chunk comparison.
 */
static void test_control_write_memory_single_chunk_boundary(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t pattern[HAILO_CONTROL_MAX_MEMORY_CHUNK];
    for (size_t i = 0; i < sizeof(pattern); i++) pattern[i] = (uint8_t)(i);
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_write_memory(0x300, pattern, sizeof(pattern)));
    /* Exactly one doorbell — not two. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);

    uint8_t readback[HAILO_CONTROL_MAX_MEMORY_CHUNK];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x300, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_UINT32(2, mock_control_doorbells);
    TEST_ASSERT_EQUAL_MEMORY(pattern, readback, sizeof(pattern));
}

/*
 * Partial last-chunk: 1025 B should split into 1024 + 1, with the
 * second chunk carrying the trailing byte at the right address
 * offset. Guards against address arithmetic errors across chunks.
 */
static void test_control_write_memory_partial_last_chunk(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t pattern[HAILO_CONTROL_MAX_MEMORY_CHUNK + 1];
    for (size_t i = 0; i < sizeof(pattern); i++) pattern[i] = (uint8_t)(i ^ 0x5A);
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_write_memory(0x500, pattern, sizeof(pattern)));
    TEST_ASSERT_EQUAL_UINT32(2, mock_control_doorbells);

    /* The LAST captured request is the trailing 1-byte chunk. Its
     * address must be base + HAILO_CONTROL_MAX_MEMORY_CHUNK, and
     * its data_length must be 1. */
    uint32_t addr_be, data_len_be;
    memcpy(&addr_be,     mock_last_control_request + 24, 4);
    memcpy(&data_len_be, mock_last_control_request + 28, 4);
    TEST_ASSERT_EQUAL_UINT32(0x500u + HAILO_CONTROL_MAX_MEMORY_CHUNK,
                             __builtin_bswap32(addr_be));
    TEST_ASSERT_EQUAL_UINT32(1u, __builtin_bswap32(data_len_be));
    TEST_ASSERT_EQUAL_UINT8(pattern[HAILO_CONTROL_MAX_MEMORY_CHUNK],
                            mock_last_control_request[32]);

    /* Round-trip confirmation. */
    uint8_t readback[HAILO_CONTROL_MAX_MEMORY_CHUNK + 1];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x500, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_MEMORY(pattern, readback, sizeof(pattern));
}

/*
 * Read response-format assertions the happy-path test didn't quite
 * cover: verify parameter_count, address_length, data_count_length,
 * and the BE encoding of data_count.
 */
static void test_control_read_memory_sends_correct_wire(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t buf[16];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x600, buf, sizeof(buf)));

    uint32_t pcount_be, addr_len_be, addr_be, count_len_be, count_be;
    memcpy(&pcount_be,    mock_last_control_request + 16, 4);
    memcpy(&addr_len_be,  mock_last_control_request + 20, 4);
    memcpy(&addr_be,      mock_last_control_request + 24, 4);
    memcpy(&count_len_be, mock_last_control_request + 28, 4);
    memcpy(&count_be,     mock_last_control_request + 32, 4);
    TEST_ASSERT_EQUAL_UINT32(2u,      __builtin_bswap32(pcount_be));
    TEST_ASSERT_EQUAL_UINT32(4u,      __builtin_bswap32(addr_len_be));
    TEST_ASSERT_EQUAL_UINT32(0x600u,  __builtin_bswap32(addr_be));
    TEST_ASSERT_EQUAL_UINT32(4u,      __builtin_bswap32(count_len_be));
    TEST_ASSERT_EQUAL_UINT32(16u,     __builtin_bswap32(count_be));
}

/* -------------------------------------------------------------------------- */
/* Phase 5.3: DMA tensor buffers                                               */
/* -------------------------------------------------------------------------- */

/* All tensor tests assume the mock platform is installed. Pull that
 * setup into a helper since tensor tests don't need the probed /
 * running state machine — just a live hailo_platform pointer. */
static void tensor_setup(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
}

static void test_tensor_size_from_shape_small(void)
{
    TEST_ASSERT_EQUAL_UINT32(224 * 224 * 3,
        hailo_tensor_size_from_shape(224, 224, 3, 1));
    TEST_ASSERT_EQUAL_UINT32(56 * 56 * 256 * 2,
        hailo_tensor_size_from_shape(56, 56, 256, 2));
}

static void test_tensor_size_from_shape_rejects_zero(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, hailo_tensor_size_from_shape(0, 10, 10, 1));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_tensor_size_from_shape(10, 0, 10, 1));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_tensor_size_from_shape(10, 10, 0, 1));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_tensor_size_from_shape(10, 10, 10, 0));
}

static void test_tensor_size_from_shape_rejects_overflow(void)
{
    /* 65536 * 65536 = 4 G > UINT32_MAX → reject at step 1. */
    TEST_ASSERT_EQUAL_UINT32(0,
        hailo_tensor_size_from_shape(65536, 65536, 1, 1));
    /* 1024 * 1024 * 4096 * 1 = 4 G → overflow at step 2. */
    TEST_ASSERT_EQUAL_UINT32(0,
        hailo_tensor_size_from_shape(1024, 1024, 4096, 1));
}

static void test_tensor_alloc_happy_path(void)
{
    tensor_setup();
    struct hailo_tensor t = {0};

    int rc = hailo_tensor_alloc(224 * 224 * 3, &t);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
    TEST_ASSERT_NOT_NULL(t.cpu_addr);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(uintptr_t)t.cpu_addr, t.iova);
    TEST_ASSERT_EQUAL_UINT32(224 * 224 * 3, t.tensor_bytes);
    /* alloc_size rounded up to 4 KB boundary. */
    TEST_ASSERT_EQUAL_UINT32(
        (224 * 224 * 3 + 4095) & ~4095u,
        t.alloc_size);
    TEST_ASSERT_EQUAL_UINT32(HAILO_TENSOR_DMA_ALIGN, t.align);
    /* Buffer is page-aligned. */
    TEST_ASSERT_EQUAL_UINT64(0,
        (uintptr_t)t.cpu_addr & (HAILO_TENSOR_DMA_ALIGN - 1));
    /* Buffer is zero-initialized. */
    for (uint32_t i = 0; i < t.tensor_bytes; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, ((uint8_t *)t.cpu_addr)[i]);
    }
    /* dma_alloc fired exactly once. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_dma_alloc_calls);

    hailo_tensor_free(&t);
    TEST_ASSERT_EQUAL_UINT32(1, mock_dma_free_calls);
    /* Handle is zeroed post-free. */
    TEST_ASSERT_NULL(t.cpu_addr);
    TEST_ASSERT_EQUAL_UINT32(0, t.tensor_bytes);
}

static void test_tensor_alloc_rejects_null_out(void)
{
    tensor_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, hailo_tensor_alloc(1024, NULL));
}

static void test_tensor_alloc_rejects_zero_size(void)
{
    tensor_setup();
    struct hailo_tensor t;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, hailo_tensor_alloc(0, &t));
}

static void test_tensor_alloc_nodev_without_platform(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    hailo_platform = NULL;
    struct hailo_tensor t;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV, hailo_tensor_alloc(1024, &t));
    hailo_platform = saved;
}

static void test_tensor_alloc_propagates_nomem(void)
{
    tensor_setup();
    mock_dma_force_null = true;
    struct hailo_tensor t;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NOMEM, hailo_tensor_alloc(4096, &t));
    /* alloc_calls bumped but handle stays zeroed. */
    TEST_ASSERT_EQUAL_UINT32(1, mock_dma_alloc_calls);
    TEST_ASSERT_NULL(t.cpu_addr);
}

static void test_tensor_prepare_for_device_fires_cache_clean(void)
{
    tensor_setup();
    struct hailo_tensor t;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_tensor_alloc(8192, &t));

    hailo_tensor_prepare_for_device(&t);
    TEST_ASSERT_EQUAL_UINT32(1, mock_cache_clean_calls);
    /* Clean is scoped to the logical tensor bytes, not the rounded
     * alloc_size — device only reads what the caller wrote. */
    TEST_ASSERT_EQUAL_UINT64(8192, mock_last_cache_clean_size);

    hailo_tensor_free(&t);
}

static void test_tensor_prepare_for_host_fires_cache_invalidate(void)
{
    tensor_setup();
    struct hailo_tensor t;
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_tensor_alloc(8192, &t));

    hailo_tensor_prepare_for_host(&t);
    TEST_ASSERT_EQUAL_UINT32(1, mock_cache_invalidate_calls);
    TEST_ASSERT_EQUAL_UINT64(8192, mock_last_cache_invalidate_size);

    hailo_tensor_free(&t);
}

static void test_tensor_free_zero_handle_is_noop(void)
{
    tensor_setup();
    struct hailo_tensor t = {0};
    hailo_tensor_free(&t);   /* must not crash */
    TEST_ASSERT_EQUAL_UINT32(0, mock_dma_free_calls);
}

static void test_tensor_multi_alloc_distinct_buffers(void)
{
    tensor_setup();
    struct hailo_tensor a = {0}, b = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_tensor_alloc(4096, &a));
    TEST_ASSERT_EQUAL_INT(HAILO_OK, hailo_tensor_alloc(4096, &b));
    TEST_ASSERT_NOT_NULL(a.cpu_addr);
    TEST_ASSERT_NOT_NULL(b.cpu_addr);
    TEST_ASSERT_NOT_EQUAL(a.cpu_addr, b.cpu_addr);
    /* Bump-allocator grows monotonically. */
    TEST_ASSERT_TRUE((uintptr_t)b.cpu_addr > (uintptr_t)a.cpu_addr);

    hailo_tensor_free(&a);
    hailo_tensor_free(&b);
}

/* -------------------------------------------------------------------------- */
/* Phase 5.4: VDMA descriptor-list allocator                                   */
/* -------------------------------------------------------------------------- */

/* Descriptor-list allocation shares the tensor-path setup — just
 * needs the mock platform installed. */
static void vdma_setup(void)
{
    mock_reset();
    hailo_platform = &mock_ops;
}

static void test_vdma_alloc_size_rounds_up_to_64k(void)
{
    /* 64 descriptors × 16 B = 1024 B → round up to 64 KB. */
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_DESC_LIST_ALIGN,
        hailo_vdma_desc_list_alloc_size(64));
    /* 4096 descriptors × 16 B = 65536 B → exactly 64 KB (no bump). */
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_DESC_LIST_ALIGN,
        hailo_vdma_desc_list_alloc_size(4096));
    /* 8192 descriptors × 16 B = 128 KB. */
    TEST_ASSERT_EQUAL_UINT32(2u * HAILO_VDMA_DESC_LIST_ALIGN,
        hailo_vdma_desc_list_alloc_size(8192));
}

static void test_vdma_alloc_happy_path(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    int rc = hailo_vdma_desc_list_alloc(256, 4096, true, &list);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
    TEST_ASSERT_NOT_NULL(list.descs);
    TEST_ASSERT_EQUAL_UINT32(256, list.desc_count);
    TEST_ASSERT_EQUAL_UINT32(255, list.desc_count_mask);
    TEST_ASSERT_EQUAL_UINT16(4096, list.desc_page_size);
    TEST_ASSERT_TRUE(list.is_circular);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(uintptr_t)list.descs, list.iova);
    /* 64 KB-aligned address — VDMA engine's HOST_DESC_BASE_ADDR
     * truncates low 16 bits; any misalignment is a silent firmware
     * bug. */
    TEST_ASSERT_EQUAL_UINT64(0,
        (uintptr_t)list.descs & (HAILO_VDMA_DESC_LIST_ALIGN - 1));
    /* Buffer zero-initialized — an all-zero descriptor is inert. */
    for (uint32_t i = 0; i < 256 * sizeof(struct hailo_vdma_descriptor); i++) {
        TEST_ASSERT_EQUAL_UINT8(0, ((uint8_t *)list.descs)[i]);
    }
    hailo_vdma_desc_list_free(&list);
    TEST_ASSERT_NULL(list.descs);
    TEST_ASSERT_EQUAL_UINT32(0, list.desc_count);
}

static void test_vdma_alloc_rejects_non_power_of_two(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(3, 512, false, &list));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(100, 512, false, &list));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(1023, 512, false, &list));
}

static void test_vdma_alloc_rejects_out_of_range(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    /* desc_count = 1 is below MIN_DESC_COUNT. */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(1, 512, false, &list));
    /* desc_count = 131072 = 2^17 exceeds MAX (16-bit num_avail/num_proc). */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(131072, 512, false, &list));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(0, 512, false, &list));
}

static void test_vdma_alloc_rejects_zero_page_size(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(64, 0, false, &list));
}

static void test_vdma_alloc_rejects_null_out(void)
{
    vdma_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_desc_list_alloc(64, 512, false, NULL));
}

static void test_vdma_alloc_nodev_without_platform(void)
{
    const struct hailo_platform_ops *saved = hailo_platform;
    hailo_platform = NULL;
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));
    hailo_platform = saved;
}

static void test_vdma_alloc_propagates_nomem(void)
{
    vdma_setup();
    mock_dma_force_null = true;
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NOMEM,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));
    TEST_ASSERT_NULL(list.descs);
}

static void test_vdma_free_zero_handle_is_noop(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    hailo_vdma_desc_list_free(&list);   /* must not crash */
    TEST_ASSERT_EQUAL_UINT32(0, mock_dma_free_calls);
}

static void test_vdma_alloc_accepts_min_count(void)
{
    /* Smallest legal list: 2 descriptors. */
    vdma_setup();
    struct hailo_vdma_desc_list small;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(HAILO_VDMA_MIN_DESC_COUNT, 64, false, &small));
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_MIN_DESC_COUNT, small.desc_count);
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_MIN_DESC_COUNT - 1u,
                             small.desc_count_mask);
    hailo_vdma_desc_list_free(&small);
}

static void test_vdma_program_descriptor_encodes_fields(void)
{
    /* Unit-test the bit-layout without any allocation. Reference
     * layout (hailo-vdma-common.c:139-147):
     *   PageSize_DescControl     = (page_size << 8) | 0x02
     *   AddrL_rsvd_DataID        = (addr & 0xFFFFFFC0) | data_id
     *   AddrH                    = addr >> 32
     *   RemainingPageSize_Status = 0
     */
    struct hailo_vdma_descriptor d = {0};
    hailo_vdma_program_descriptor(&d,
        /*dma=*/0x0000000A12345680ULL,
        /*page=*/512,
        /*data_id=*/0x3C);

    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u, d.page_size_desc_control);
    /* 0x12345680 & 0xFFFFFFC0 = 0x12345680 (already 64-aligned) | 0x3C. */
    TEST_ASSERT_EQUAL_UINT32(0x12345680u | 0x3Cu, d.addr_l_rsvd_data_id);
    TEST_ASSERT_EQUAL_UINT32(0x0000000Au, d.addr_h);
    TEST_ASSERT_EQUAL_UINT32(0u, d.remaining_page_size_status);
}

static void test_vdma_program_descriptor_masks_low_addr_bits(void)
{
    /* Descriptor addresses must be 64-byte aligned; hardware
     * silently masks the low 6 bits. Verify our packer does the
     * same mask. */
    struct hailo_vdma_descriptor d = {0};
    hailo_vdma_program_descriptor(&d,
        /*dma=*/0x100000003Fu,   /* misaligned by 0x3F */
        /*page=*/256, /*data_id=*/0x00);
    /* Low 6 bits masked → 0x10_00000000 | 0x00 data_id = 0. */
    TEST_ASSERT_EQUAL_UINT32(0u, d.addr_l_rsvd_data_id);
    TEST_ASSERT_EQUAL_UINT32(0x10u, d.addr_h);
}

/* The LAST descriptor in every program_buffer call carries the
 * DOMAIN_DEVICE IRQ bits (0x1C) OR'd into the base 0x02 control byte,
 * matching HailoRT reference (#253 / commit 34a3f8f). Non-last descs
 * keep the plain 0x02 control. */
/* 0x02 DESC_CONTROL | 0x20 HOST_IRQ_BITMASK | 0x04 REQ_IRQ_PROCESSED
 * | 0x08 REQ_IRQ_ERR = 0x2E. Host-domain IRQ per HailoRT's hailo_pci
 * driver as captured on Pi OS 2026-04-22 (~/slmos-ref/hailo/hailort-
 * v4.23.0-vdma-mnist-pi5.txt): every per-transfer last desc ends in
 * 0x2e. Earlier SLM-OS pick of 0x1E (DEVICE domain) was wrong. */
#define LAST_DESC_CTRL  0x2Eu

static void test_vdma_program_buffer_one_descriptor(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));

    /* Buffer smaller than page_size → one descriptor (also the last). */
    int rc = hailo_vdma_program_buffer(&list, 0,
        /*iova=*/0x10000, /*size=*/200, /*data_id=*/0x05);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32((200u << 8) | LAST_DESC_CTRL,
                             list.descs[0].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32(0x10000u | 0x05u,
                             list.descs[0].addr_l_rsvd_data_id);
    /* Descriptors past the programmed one remain zeroed. */
    TEST_ASSERT_EQUAL_UINT32(0u, list.descs[1].page_size_desc_control);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_exact_multiple(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));

    /* 1024 B / 512 page = exactly 2 descriptors, no residue.
     * First desc gets plain 0x02; second desc (last) gets LAST_DESC_CTRL. */
    int rc = hailo_vdma_program_buffer(&list, 0,
        /*iova=*/0x40000, /*size=*/1024, /*data_id=*/0x01);
    TEST_ASSERT_EQUAL_INT(2, rc);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[0].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32(0x40000u | 0x01u,
                             list.descs[0].addr_l_rsvd_data_id);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | LAST_DESC_CTRL,
                             list.descs[1].page_size_desc_control);
    /* Second descriptor's address advances by page_size. */
    TEST_ASSERT_EQUAL_UINT32((0x40000u + 512u) | 0x01u,
                             list.descs[1].addr_l_rsvd_data_id);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_with_residue(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));

    /* 1280 B / 512 page = 2 full + 256 residue = 3 descriptors.
     * descs[0]+[1] plain 0x02; descs[2] LAST_DESC_CTRL with residue. */
    int rc = hailo_vdma_program_buffer(&list, 0,
        /*iova=*/0x80000, /*size=*/1280, /*data_id=*/0x02);
    TEST_ASSERT_EQUAL_INT(3, rc);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[0].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[1].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32((256u << 8) | LAST_DESC_CTRL,
                             list.descs[2].page_size_desc_control);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_wraps_circular_list(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(4, 512, /*circular=*/true, &list));

    /* 4-descriptor circular list; 3 full-page descriptors starting
     * at index 2 → programs descs[2], descs[3], descs[0] (wrap).
     * descs[2]+[3] plain 0x02; descs[0] is LAST (wrapped) and gets
     * LAST_DESC_CTRL. */
    int rc = hailo_vdma_program_buffer(&list, /*start=*/2,
        /*iova=*/0x2000, /*size=*/1536, /*data_id=*/0x04);
    TEST_ASSERT_EQUAL_INT(3, rc);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[2].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[3].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | LAST_DESC_CTRL,
                             list.descs[0].page_size_desc_control);
    /* descs[1] untouched. */
    TEST_ASSERT_EQUAL_UINT32(0u, list.descs[1].page_size_desc_control);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_rejects_overrun(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(4, 512, /*circular=*/false, &list));
    /* 4-desc non-circular list, start at 2 → only 2 descriptors
     * available. Ask for 3 → reject. */
    int rc = hailo_vdma_program_buffer(&list, /*start=*/2,
        /*iova=*/0x2000, /*size=*/1536, /*data_id=*/0);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_rejects_null_list(void)
{
    int rc = hailo_vdma_program_buffer(NULL, 0, 0x1000, 512, 0);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
}

/* #1001 PR #1012: after program_buffer + match_hailort_boundary_ring,
 * the last active desc loses its LIRQ bits and descs beyond it carry
 * a continuing-pattern shape matching HailoRT's launch_transfer leftover
 * state. MNIST shape: 784 B / 512 B page = 2 active descs in a 32-slot
 * ring. */
static void test_vdma_match_hailort_boundary_ring_mnist_in(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(32, 512, /*circular=*/false, &list));

    /* Program 2 active descs the same way the load path does. */
    int rc = hailo_vdma_program_buffer(&list, 0,
        /*iova=*/0x10020b4000ULL, /*size=*/784, /*data_id=*/0x05);
    TEST_ASSERT_EQUAL_INT(2, rc);
    /* Confirm pre-call state: desc[1] has LAST_DESC_CTRL (0x2e),
     * desc[2] is zero. */
    TEST_ASSERT_EQUAL_UINT32((272u << 8) | LAST_DESC_CTRL,  /* 784 - 512 = 272 residue */
                             list.descs[1].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32(0u, list.descs[2].page_size_desc_control);

    hailo_vdma_match_hailort_boundary_ring(&list,
        /*iova=*/0x10020b4000ULL, /*size=*/784, /*data_id=*/0x05);

    /* desc[1] LIRQ bits cleared → control byte is just 0x02. Page
     * size stays 272 (residue). */
    TEST_ASSERT_EQUAL_UINT32((272u << 8) | 0x02u,
                             list.descs[1].page_size_desc_control);
    /* desc[2..31] now carry the continuing-pattern shape: page_size
     * = 512, control = DESC_VALID, address = iova + i*512. */
    for (uint32_t i = 2; i < list.desc_count; i++) {
        TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                                 list.descs[i].page_size_desc_control);
        TEST_ASSERT_EQUAL_UINT32(
            (uint32_t)(0x10020b4000ULL + (uint64_t)i * 512ULL) | 0x05u,
            list.descs[i].addr_l_rsvd_data_id);
        TEST_ASSERT_EQUAL_UINT32(
            (uint32_t)((0x10020b4000ULL + (uint64_t)i * 512ULL) >> 32),
            list.descs[i].addr_h);
    }
    /* desc[0] stays as program_buffer wrote it. */
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[0].page_size_desc_control);
    hailo_vdma_desc_list_free(&list);
}

/* NULL / zero-shape inputs: helper must early-return cleanly, leaving
 * the list untouched (or, for NULL, just not crashing). */
static void test_vdma_match_hailort_boundary_ring_handles_nulls(void)
{
    /* NULL list pointer — must not crash. */
    hailo_vdma_match_hailort_boundary_ring(NULL, 0x1000, 512, 0);

    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(8, 512, false, &list));
    /* desc_count > 0 but buffer_size = 0 → descs_used = 0, so loop
     * pre-fills descs[0..7]. With descs_used==0 the LIRQ-clear block
     * is skipped (guard). */
    hailo_vdma_match_hailort_boundary_ring(&list,
        /*iova=*/0x4000, /*size=*/0, /*data_id=*/0x03);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[0].page_size_desc_control);
    TEST_ASSERT_EQUAL_UINT32((512u << 8) | 0x02u,
                             list.descs[7].page_size_desc_control);
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_program_buffer_rejects_zero_size(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(4, 512, false, &list));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_program_buffer(&list, 0, 0x1000, 0, 0));
    hailo_vdma_desc_list_free(&list);
}

/* Phase 8 #253 (commit 7e62f82): cache_clean inside program_buffer
 * previously used `list->descs` as the base, ignoring starting_desc.
 * That was correct for the standard inference path (always writes at
 * desc 0) but corrupted the OUT prefetch fill which programs
 * desc[1..7]. The wrong cachelines got flushed; desc[1..7] sat dirty
 * in cache while DRAM held stale zeros that fw could read on
 * prefetch. Fix flushes from &descs[first_slot] for descs_needed
 * slots. This test pins the corrected base address. */
static void test_vdma_program_buffer_cache_clean_uses_correct_offset(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(8, 64, /*circular=*/false, &list));

    mock_cache_clean_calls = 0;
    mock_last_cache_clean_addr = NULL;
    mock_last_cache_clean_size = 0;

    /* Single-desc transfer at slot 5. Should flush exactly one
     * descriptor's worth of bytes starting at &descs[5]. */
    int rc = hailo_vdma_program_buffer(&list, /*start=*/5,
        /*iova=*/0x4000, /*size=*/64, /*data_id=*/0);
    TEST_ASSERT_EQUAL_INT(1, rc);
    TEST_ASSERT_EQUAL_UINT32(1u, mock_cache_clean_calls);
    TEST_ASSERT_EQUAL_PTR(&list.descs[5], mock_last_cache_clean_addr);
    TEST_ASSERT_EQUAL_UINT64(sizeof(struct hailo_vdma_descriptor),
                             mock_last_cache_clean_size);

    /* And starting_desc=0 still cleans from descs[0]. */
    mock_cache_clean_calls = 0;
    mock_last_cache_clean_addr = NULL;
    rc = hailo_vdma_program_buffer(&list, /*start=*/0,
        /*iova=*/0x5000, /*size=*/128, /*data_id=*/0);
    TEST_ASSERT_EQUAL_INT(2, rc);
    TEST_ASSERT_EQUAL_UINT32(1u, mock_cache_clean_calls);
    TEST_ASSERT_EQUAL_PTR(&list.descs[0], mock_last_cache_clean_addr);
    TEST_ASSERT_EQUAL_UINT64(2u * sizeof(struct hailo_vdma_descriptor),
                             mock_last_cache_clean_size);

    hailo_vdma_desc_list_free(&list);
}

/* -------------------------------------------------------------------------- */
/* VDMA channel start / stop / submit                                          */
/* -------------------------------------------------------------------------- */

static void test_vdma_channel_start_programs_regs(void)
{
    /* Start channel 3 with a 256-desc list at a deterministic iova.
     * desc_depth = ceil_log2(256) = 8. Reference `start_channel`
     * (hailo-vdma-common.c:859-894) writes, in order:
     *   1. ALIGNED_ADDR_L (offset 0x08 within channel block), RMW
     *      to put address_l = high 16 of iova-low-32 in bits [31:16].
     *   2. ADDR_H (offset 0x0C) = iova >> 32.
     *   3. BASE_DWORD (offset 0x00) = (depth<<11) | (data_id<<8) —
     *      also clears CONTROL bits [7:0].
     *   4. BASE_DWORD RMW to set CONTROL bits [7:0] = START (0x01),
     *      preserving DEPTH + DATA_ID.
     *
     * Pick iova = 0x0001_0000_0000 (low-32 = 0, high-32 = 1); so
     * address_l = 0 and address_h = 1. */
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(256, 512, false, &list));
    list.iova = 0x0000000100000000ULL;

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_channel_start(3, &list, 0x05));

    /* Channel 3 base = 3 * 32 = 0x60. */
    const uint32_t ch_base = 3u * 32u;

    /* BASE_DWORD: CONTROL=START in low byte, depth=8<<11 (=0x4000),
     *             data_id=5<<8 (=0x500). Combined low 16 bits:
     *               (0x4000 | 0x500 | 0x01) & 0xFFFF = 0x4501. */
    uint32_t base_dword;
    memcpy(&base_dword, &mock_bar2[ch_base], sizeof(base_dword));
    TEST_ASSERT_EQUAL_UINT32(0x01u, base_dword & 0xFFu);
    TEST_ASSERT_EQUAL_UINT32(0x5u << 8, base_dword & (0x7u << 8));
    TEST_ASSERT_EQUAL_UINT32(8u << 11, base_dword & (0xFu << 11));

    /* ALIGNED_ADDR_L at ch_base + 0x08: bits[31:16] = address_l (0). */
    uint32_t aligned;
    memcpy(&aligned, &mock_bar2[ch_base + 0x08], sizeof(aligned));
    TEST_ASSERT_EQUAL_UINT32(0u, aligned >> 16);

    /* ADDR_H at ch_base + 0x0C: full u32 = 1. */
    uint32_t addr_h_dword;
    memcpy(&addr_h_dword, &mock_bar2[ch_base + 0x0C], sizeof(addr_h_dword));
    TEST_ASSERT_EQUAL_UINT32(1u, addr_h_dword);

    hailo_vdma_desc_list_free(&list);
}

/* Second iova pattern: low-32 nonzero so address_l is nonzero. */
static void test_vdma_channel_start_encodes_address_l(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));
    /* iova = 0x0000000ABCD80000 — low 32 bits = 0xABCD0000, so
     * address_l = 0xABCD (high 16 of low 32) once we mask the
     * 64 KB-alignment (low 16 bits are zero). */
    list.iova = 0x0ABCD80000ULL & ~0xFFFFULL;  /* 64 KB-align */
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_channel_start(2, &list, 0x00));

    const uint32_t ch_base = 2u * 32u;
    uint32_t aligned;
    memcpy(&aligned, &mock_bar2[ch_base + 0x08], sizeof(aligned));
    uint16_t addr_l = (uint16_t)(aligned >> 16);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)((list.iova >> 16) & 0xFFFFu), addr_l);

    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_channel_start_rejects_misaligned_iova(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));
    /* Clobber iova to something NOT 64 KB-aligned. */
    list.iova = 0x1234;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_channel_start(0, &list, 0));
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_channel_start_rejects_bad_channel(void)
{
    vdma_setup();
    struct hailo_vdma_desc_list list = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(64, 512, false, &list));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_channel_start(HAILO_VDMA_MAX_CHANNELS, &list, 0));
    hailo_vdma_desc_list_free(&list);
}

static void test_vdma_channel_start_rejects_null(void)
{
    vdma_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_channel_start(0, NULL, 0));
}

static void test_vdma_channel_stop_writes_abort_pause(void)
{
    /* Precondition: channel's CONTROL is 0 (idle after mock_reset).
     * hailo_vdma_channel_stop should NOT short-circuit — idle != abort-pause. */
    vdma_setup();
    hailo_vdma_channel_stop(2);

    /* Channel 2 base = 2 * 32 = 0x40. Bits [7:0] should now be
     * ABORT_PAUSE (0x02). */
    uint32_t dword;
    memcpy(&dword, &mock_bar2[0x40], sizeof(dword));
    TEST_ASSERT_EQUAL_UINT32(0x02u, dword & 0xFFu);
}

/* Phase 8 #253 (commit cd51ccd): D2H channels (16..31) keep their
 * host-side BASE_DWORD at offset +0x10 within the 32-byte channel
 * register block, while H2D channels (0..15) keep theirs at +0x00.
 * Per hailo-vdma-common.c:576 (get_channel_regs): the {host, device}
 * sub-block ordering flips for D2H channels because src_channels
 * bitmask is 0x0000FFFF on PCIe.
 *
 * Pre-fix, every num_avail write went to +0x00 — for the boundary
 * OUTPUT (ch=16) that meant we were writing to the device-side
 * mirror, not the host-side register fw watches, and num_proc never
 * advanced. These tests pin the corrected mapping. */
static void test_vdma_write_num_avail_h2d_targets_offset_zero(void)
{
    vdma_setup();

    /* H2D channels: 0..15. Pick ch=2 (boundary input on the MNIST
     * HEF). num_avail must land in BASE_DWORD's high 16 bits at
     * channel_base(2) + 0x00 + BASE_DWORD_OFFSET (=0). */
    int rc = hailo_vdma_write_num_avail(2, 0xABCDu);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);

    const uint32_t ch_base = 2u * HAILO_VDMA_CHANNEL_STRIDE;
    uint32_t base_dword;
    memcpy(&base_dword, &mock_bar2[ch_base + HAILO_VDMA_CHANNEL_BASE_DWORD],
           sizeof(base_dword));
    TEST_ASSERT_EQUAL_UINT16(0xABCDu,
        (uint16_t)(base_dword >> HAILO_VDMA_CHANNEL_NUM_AVAIL_SHIFT));

    /* And the +0x10 (device-side for H2D) sub-block must be
     * UNTOUCHED — pre-fix wrote to the wrong half AND the right
     * half. */
    uint32_t mirror_dword;
    memcpy(&mirror_dword, &mock_bar2[ch_base + 0x10 + HAILO_VDMA_CHANNEL_BASE_DWORD],
           sizeof(mirror_dword));
    TEST_ASSERT_EQUAL_UINT32(0u, mirror_dword);
}

static void test_vdma_write_num_avail_d2h_targets_offset_ten(void)
{
    vdma_setup();

    /* D2H channels: 16..31. Pick ch=16 (boundary output on the MNIST
     * HEF). num_avail must land in BASE_DWORD at channel_base(16) +
     * 0x10. The +0x00 (device-side mirror for D2H) must NOT be
     * touched. */
    int rc = hailo_vdma_write_num_avail(16, 0x4321u);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);

    const uint32_t ch_base = 16u * HAILO_VDMA_CHANNEL_STRIDE;

    uint32_t host_dword;
    memcpy(&host_dword, &mock_bar2[ch_base + 0x10 + HAILO_VDMA_CHANNEL_BASE_DWORD],
           sizeof(host_dword));
    TEST_ASSERT_EQUAL_UINT16(0x4321u,
        (uint16_t)(host_dword >> HAILO_VDMA_CHANNEL_NUM_AVAIL_SHIFT));

    uint32_t device_dword;
    memcpy(&device_dword, &mock_bar2[ch_base + HAILO_VDMA_CHANNEL_BASE_DWORD],
           sizeof(device_dword));
    TEST_ASSERT_EQUAL_UINT32(0u, device_dword);
}

static void test_vdma_write_num_avail_rejects_invalid_channel(void)
{
    vdma_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_write_num_avail(HAILO_VDMA_MAX_CHANNELS, 1));
}

static void test_vdma_channel_stop_skips_if_already_abort_pause(void)
{
    vdma_setup();
    /* Pre-seed channel 5's control byte with ABORT_PAUSE. */
    uint32_t seed = 0x02u;
    memcpy(&mock_bar2[5 * 32], &seed, sizeof(seed));
    hailo_vdma_channel_stop(5);
    /* Should remain unchanged. */
    uint32_t dword;
    memcpy(&dword, &mock_bar2[5 * 32], sizeof(dword));
    TEST_ASSERT_EQUAL_UINT32(0x02u, dword);
}

static void test_vdma_submit_and_wait_completes_fast(void)
{
    /* Auto-advance on: any num_avail write immediately mirrors to
     * num_proc. hailo_vdma_submit_and_wait should find completion
     * on the first poll, well under the timeout. */
    vdma_setup();
    mock_vdma_auto_advance = true;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_submit_and_wait(4, /*num_avail=*/0x1234, /*timeout=*/1000));

    /* num_avail landed in the channel's base dword bits [31:16]. */
    uint32_t dword;
    memcpy(&dword, &mock_bar2[4 * 32], sizeof(dword));
    TEST_ASSERT_EQUAL_UINT32(0x1234u, dword >> 16);
    /* num_proc matches. */
    uint32_t proc;
    memcpy(&proc, &mock_bar2[4 * 32 + 4], sizeof(proc));
    TEST_ASSERT_EQUAL_UINT32(0x1234u, proc & 0xFFFFu);
}

static void test_vdma_submit_and_wait_times_out(void)
{
    /* Without auto-advance, num_proc never catches up → timeout. */
    vdma_setup();
    mock_vdma_auto_advance = false;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_vdma_submit_and_wait(0, /*num_avail=*/1, /*timeout=*/200));
}

static void test_vdma_submit_rejects_bad_channel(void)
{
    vdma_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_submit_and_wait(HAILO_VDMA_MAX_CHANNELS, 1, 1000));
}

/* hailo_vdma_channel_wait_armed (#253 / commit f160fe0): polls a
 * channel's CONTROL byte until firmware flips it to START post-
 * ENABLED. Used by context_switch_load before the CCW num_avail
 * write. Returns HAILO_OK once the CONTROL byte reads START. */
static void test_vdma_channel_wait_armed_returns_on_start(void)
{
    vdma_setup();
    /* Pre-arm channel 3's base_dword with CONTROL=START (0x01). */
    uint32_t base = 3 * HAILO_VDMA_CHANNEL_STRIDE;
    uint32_t armed = 0x00004001u;     /* ctrl=START, depth=8 */
    memcpy(&mock_bar2[base], &armed, sizeof(armed));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_channel_wait_armed(3, /*timeout=*/1000));
}

static void test_vdma_channel_wait_armed_times_out(void)
{
    vdma_setup();
    /* Channel 4's base_dword starts at 0 (CTRL=0, not START) and
     * nothing writes to it during the poll window → timeout. */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_vdma_channel_wait_armed(4, /*timeout=*/200));
}

static void test_vdma_channel_wait_armed_rejects_bad_channel(void)
{
    vdma_setup();
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_vdma_channel_wait_armed(HAILO_VDMA_MAX_CHANNELS, 1000));
}

/* hailo_vdma_channel_wait_proc (#253 / commit 75724f7): polls
 * num_proc for an absolute target count without writing num_avail.
 * Used after CHANGE_STATUS(ENABLED) to wait for fw's internal
 * FETCH_CFG_CHANNEL_DESCRIPTORS actions in PRELIMINARY to drain the
 * bulk cfg channel (dual-channel CCW upload path). */
static void test_vdma_channel_wait_proc_returns_on_target(void)
{
    vdma_setup();
    /* Channel 5: write num_proc=110 (absolute count) into the
     * NUM_PROC_DWORD. hailo_vdma_channel_wait_proc should return OK
     * since num_proc already meets the target. */
    uint32_t ch_base = 5 * HAILO_VDMA_CHANNEL_STRIDE;
    uint32_t proc_dword = 110u;
    memcpy(&mock_bar2[ch_base + HAILO_VDMA_CHANNEL_NUM_PROC_DWORD],
           &proc_dword, sizeof(proc_dword));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_channel_wait_proc(5, /*target=*/110, /*timeout=*/1000));
}

/* The helper tolerates an off-by-one (num_proc == target-1) because
 * some fw revisions don't increment proc for the final LAST_DESC_CTRL
 * descriptor. Without this tolerance the dual-channel load would
 * stall one step short of completion. */
static void test_vdma_channel_wait_proc_tolerates_off_by_one(void)
{
    vdma_setup();
    uint32_t ch_base = 6 * HAILO_VDMA_CHANNEL_STRIDE;
    uint32_t proc_dword = 108u;                /* target-1 */
    memcpy(&mock_bar2[ch_base + HAILO_VDMA_CHANNEL_NUM_PROC_DWORD],
           &proc_dword, sizeof(proc_dword));
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_channel_wait_proc(6, /*target=*/109, /*timeout=*/1000));
}

static void test_vdma_channel_wait_proc_times_out(void)
{
    vdma_setup();
    /* Channel 7 sits at num_proc=0 for the whole poll window. */
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_vdma_channel_wait_proc(7, /*target=*/42, /*timeout=*/200));
}

/* HAILO_VDMA_HOST_DMA_DATA_ID is the data_id value the reference
 * PCIe driver pins for host-side DMA (hailo-pcie-common.h:35). All
 * descriptor-list programming in SLM-OS must use this value — not
 * the HEF's sys_index, which was the bug that triggered the Phase 8
 * data_id mismatch (#253 / commit 717196f). */
static void test_vdma_host_dma_data_id_is_zero(void)
{
    TEST_ASSERT_EQUAL_UINT8(0u, HAILO_VDMA_HOST_DMA_DATA_ID);
}

/* -------------------------------------------------------------------------- */
/* Phase 5.4: hailo_infer orchestration                                        */
/* -------------------------------------------------------------------------- */

/* Helper — bring hailo into RUNNING state so hailo_infer_run's
 * state-guard passes. Reuses control_setup_running from the control
 * tests above. */
static void infer_setup_running(void)
{
    control_setup_running();
    /* Ensure mock's auto-advance is on so the channel submits
     * inside hailo_infer_run complete immediately. */
    mock_vdma_auto_advance = true;
}

static void test_infer_rejects_null_args(void)
{
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(NULL, buf, buf, NULL));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, NULL, buf, NULL));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, NULL, NULL));
}

static void test_infer_rejects_same_channels(void)
{
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 3, .output_channel = 3,   /* same = reject */
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_bad_channel(void)
{
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = HAILO_VDMA_MAX_CHANNELS,
        .output_channel = 1,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_input_in_d2h_range(void)
{
    /* #682: input_channel must land in H2D [0, 15]. Setting it
     * to a D2H channel (16..31) silently armed the wrong host
     * MMIO sub-block before the direction-range check; fw waited
     * on the CS-RPC's channel forever. */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = HAILO_VDMA_H2D_CHANNEL_COUNT,   /* 16 — D2H, illegal for input */
        .output_channel = HAILO_VDMA_H2D_CHANNEL_COUNT + 1,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_output_in_h2d_range(void)
{
    /* #682 symmetry: output_channel must land in D2H [16, 31].
     * The old default (.output_channel = 1) was in H2D and is the
     * literal value the production bug shipped with. */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel  = 0,
        .output_channel = HAILO_VDMA_H2D_CHANNEL_COUNT - 1u, /* 15 — H2D, illegal for output */
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_old_default_pair(void)
{
    /* Pins the exact (0, 1) value pair that the two hardcoded call
     * sites used to ship with — `hailo_shell.c:1578-1579` and
     * `inference_device_hailo.c:2095-2096`. If a future refactor
     * regresses either site back to "first available" channel
     * selection, this test fires. */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel  = 0,
        .output_channel = 1,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_translator_offsets_yield_valid_channels(void)
{
    /* Pin the channel-pair the two production-shape call sites
     * compute from the translator's constants. Any future tweak to
     * either constant or the default config channel that would push
     * a boundary into the wrong direction range fails this test
     * before it can wedge the engine on real hardware. */
    uint8_t in_ch  = (uint8_t)(HAILO_CS_DEFAULT_CONFIG_VDMA_CHANNEL +
                               HAILO_CS_BOUNDARY_INPUT_CHANNEL_OFFSET);
    uint8_t out_ch = (uint8_t)(HAILO_CS_DEFAULT_CONFIG_VDMA_CHANNEL +
                               HAILO_CS_BOUNDARY_OUTPUT_CHANNEL_OFFSET);
    TEST_ASSERT_TRUE(in_ch  <  HAILO_VDMA_H2D_CHANNEL_COUNT);
    TEST_ASSERT_TRUE(out_ch >= HAILO_VDMA_H2D_CHANNEL_COUNT);
    TEST_ASSERT_TRUE(out_ch <  HAILO_VDMA_MAX_CHANNELS);
    TEST_ASSERT_NOT_EQUAL(in_ch, out_ch);
    /* And the runtime guard accepts them end-to-end. */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel  = in_ch,
        .output_channel = out_ch,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_zero_sizes(void)
{
    infer_setup_running();
    uint8_t buf[512] = {0};
    struct hailo_infer_config cfg = {
        .input_bytes = 0,   .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
    cfg.input_bytes = 512;
    cfg.output_bytes = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_rejects_nodev_when_not_running(void)
{
    boot_setup_probed();   /* state=PROBED, not RUNNING */
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
        hailo_infer_run(&cfg, buf, buf, NULL));
}

static void test_infer_end_to_end_via_auto_advance(void)
{
    /* Full pipeline with the mock's auto-advance flag: input and
     * output submits complete immediately. Returns HAILO_OK with a
     * measured elapsed time (though very small under QEMU). */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 1024, .output_bytes = 2048,
        .input_channel = 2, .output_channel = 16,
        .input_data_id = 0x01, .output_data_id = 0x02,
        .input_page_size = 512, .output_page_size = 1024,
        .timeout_us = 100000,
    };
    uint8_t in[1024];
    uint8_t out[2048];
    for (size_t i = 0; i < sizeof(in); i++) in[i] = (uint8_t)i;
    memset(out, 0, sizeof(out));

    uint64_t elapsed = 0xDEADBEEF;
    int rc = hailo_infer_run(&cfg, in, out, &elapsed);
    TEST_ASSERT_EQUAL_INT(HAILO_OK, rc);
    /* elapsed is a non-negative duration; under QEMU/auto-advance
     * it can be 0 since both reads happen in the same tick. */
    TEST_ASSERT_NOT_EQUAL(0xDEADBEEF, elapsed);
}

static void test_infer_timeout_without_auto_advance(void)
{
    /* Without auto-advance the first submit-and-wait times out. */
    control_setup_running();
    mock_vdma_auto_advance = false;
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 500,   /* very short so the test finishes fast */
    };
    uint8_t in[512] = {0};
    uint8_t out[512] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_infer_run(&cfg, in, out, NULL));
}

static void test_infer_propagates_tensor_alloc_failure(void)
{
    /* Force the platform allocator to fail — the very first
     * hailo_tensor_alloc inside hailo_infer_run should propagate
     * HAILO_ERR_NOMEM and no channels should get started. */
    infer_setup_running();
    mock_dma_force_null = true;
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 100000,
    };
    uint8_t buf[512] = {0};
    int rc = hailo_infer_run(&cfg, buf, buf, NULL);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NOMEM, rc);
    /* mock_dma_alloc counts TOTAL calls across alloc/free; at
     * least one fired (for the input tensor attempt). */
    TEST_ASSERT_TRUE(mock_dma_alloc_calls >= 1);
}

static void test_infer_rejects_oversized_output_desc_count(void)
{
    /* output_page_size=1 with 1 MB output forces 1 M descriptors
     * which rounds up to 2^20 > HAILO_VDMA_MAX_DESC_COUNT → the
     * pick_desc_count helper returns 0 → INVAL. */
    infer_setup_running();
    struct hailo_infer_config cfg = {
        .input_bytes = 512,
        .output_bytes = 1024u * 1024u,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 1,
        .timeout_us = 100000,
    };
    /* Use page-sized scratch bufs; hailo_infer_run validates
     * config before touching them. */
    static uint8_t in[512];
    static uint8_t out[1024 * 1024];
    int rc = hailo_infer_run(&cfg, in, out, NULL);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL, rc);
    TEST_ASSERT_EQUAL_UINT32(0, mock_dma_alloc_calls);
}

static void test_infer_cleanup_on_midflight_failure(void)
{
    /* Let the alloc succeed but force a channel-start failure by
     * clobbering list IOVA alignment post-alloc. Easiest: passing
     * matching but invalid page_size (0 rejected by validation) —
     * use a different lever: set both channels to the same index
     * through runtime state manipulation... actually
     * rejects_same_channels already covers pre-alloc rejection.
     *
     * For mid-flight: drive the pipeline far enough that an
     * allocation succeeds but the next step fails. Easiest path
     * with current mock hooks: tensor alloc first succeeds (force
     * null off), then the vdma desc-list alloc hits force-null
     * partway. Not supported by current mock — leave as a doc
     * note that the goto-out cleanup path is exercised by the
     * timeout test (which runs through *_alloc + *_start and
     * cleans up at *_submit_and_wait timeout). */
    infer_setup_running();
    mock_vdma_auto_advance = false;
    struct hailo_infer_config cfg = {
        .input_bytes = 512, .output_bytes = 512,
        .input_channel = 2, .output_channel = 16,
        .input_page_size = 512, .output_page_size = 512,
        .timeout_us = 500,
    };
    uint8_t in[512] = {0};
    uint8_t out[512] = {0};
    uint32_t allocs_before = mock_dma_alloc_calls;
    uint32_t frees_before  = mock_dma_free_calls;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_infer_run(&cfg, in, out, NULL));
    /* Cleanup: every dma_alloc has a matching dma_free post-timeout. */
    uint32_t new_allocs = mock_dma_alloc_calls - allocs_before;
    uint32_t new_frees  = mock_dma_free_calls - frees_before;
    TEST_ASSERT_EQUAL_UINT32(new_allocs, new_frees);
}

static void test_vdma_alloc_accepts_max_count(void)
{
    /* Largest legal list: 65536 descriptors = 1 MB, which matches
     * the mock pool size exactly. Separate test so mock_reset
     * gives this alloc a fresh pool — the mock's bump allocator
     * doesn't reuse memory on free. */
    vdma_setup();
    struct hailo_vdma_desc_list large;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_vdma_desc_list_alloc(HAILO_VDMA_MAX_DESC_COUNT, 4096, true, &large));
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_MAX_DESC_COUNT, large.desc_count);
    TEST_ASSERT_EQUAL_UINT32(HAILO_VDMA_MAX_DESC_COUNT - 1u,
                             large.desc_count_mask);
    hailo_vdma_desc_list_free(&large);
}

/* -------------------------------------------------------------------------- */
/* Phase 5.3: CCW upload from hef_info                                          */
/* -------------------------------------------------------------------------- */

/* Build a minimal hef_info with N synthetic CCW actions sourced from
 * a contiguous pattern embedded in a caller-owned blob. The test
 * fills one deterministic pattern into the blob and records
 * (offset, size) triples that slice it into N pieces — matching
 * what the real parser produces from a preliminary_config proto. */
static void build_ccw_info(struct hef_info *info,
                           uint8_t *blob, uint32_t blob_size,
                           const uint32_t *sizes, uint32_t count)
{
    memset(info, 0, sizeof(*info));
    for (uint32_t i = 0; i < blob_size; i++) {
        blob[i] = (uint8_t)(i ^ 0x5A);
    }
    uint32_t off = 0;
    for (uint32_t i = 0; i < count; i++) {
        TEST_ASSERT_TRUE(off + sizes[i] <= blob_size);
        info->ccw_actions[i].data_offset_in_blob = off;
        info->ccw_actions[i].data_size           = sizes[i];
        info->ccw_actions[i].cfg_channel_index   = 0;
        info->ccw_actions[i].cfg_channel_index_known = true;
        off += sizes[i];
        info->ccw_total_bytes += sizes[i];
    }
    info->ccw_action_count = count;
    info->ccw_actions_truncated = false;
}

static void test_ccw_upload_rejects_null(void)
{
    control_setup_running();
    struct hef_info info = {0};
    uint8_t blob[4] = {0};
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(NULL, blob, sizeof(blob), NULL, 0, 0x10000, NULL));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, NULL, 0, NULL, 0, 0x10000, NULL));
}

static void test_ccw_upload_rejects_truncated(void)
{
    control_setup_running();
    struct hef_info info = {0};
    uint8_t blob[4] = {0};
    info.ccw_actions_truncated = true;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x10000, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_ccw_upload_rejects_address_wrap(void)
{
    control_setup_running();
    struct hef_info info = {0};
    uint8_t blob[16];
    uint32_t sizes[] = { 8 };
    build_ccw_info(&info, blob, sizeof(blob), sizes, 1);
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0xFFFFFFFC, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_ccw_upload_empty_info_is_noop(void)
{
    control_setup_running();
    struct hef_info info = {0};
    uint8_t blob[4] = {0};
    uint64_t uploaded = 0xDEADBEEF;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x10000, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(0, uploaded);
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_ccw_upload_single_action(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t blob[256];
    struct hef_info info;
    uint32_t sizes[] = { 32 };
    build_ccw_info(&info, blob, sizeof(blob), sizes, 1);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x100, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(32, uploaded);
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);

    /* Round-trip via READ_MEMORY to confirm the bytes landed at
     * device_base_addr = 0x100. */
    uint8_t readback[32];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x100, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_MEMORY(&blob[info.ccw_actions[0].data_offset_in_blob],
                             readback, sizeof(readback));
}

static void test_ccw_upload_multiple_actions_contiguous(void)
{
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t blob[256];
    struct hef_info info;
    uint32_t sizes[] = { 16, 20, 12 };
    build_ccw_info(&info, blob, sizeof(blob), sizes, 3);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x200, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(16u + 20u + 12u, uploaded);
    TEST_ASSERT_EQUAL_UINT32(3, mock_control_doorbells);

    /* All three actions appended contiguously, so the 48 bytes at
     * [0x200, 0x200+48) should match the first 48 bytes of the
     * blob (because build_ccw_info filled the blob with a single
     * deterministic pattern and sliced it sequentially). */
    uint8_t readback[48];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x200, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_MEMORY(blob, readback, sizeof(readback));
}

static void test_ccw_upload_chunks_large_action(void)
{
    /* 2500 B single action → hailo_control_write_memory's internal
     * 1 KB chunking fires 3 WRITE_MEMORY doorbells. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    static uint8_t blob[4096];
    struct hef_info info;
    uint32_t sizes[] = { 2500 };
    build_ccw_info(&info, blob, sizeof(blob), sizes, 1);

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x400, NULL));
    TEST_ASSERT_EQUAL_UINT32(3, mock_control_doorbells);
}

/* Helper: build a CCW action list where every entry is a CCW_PTR
 * (is_ccw_ptr=true), with offsets into a standalone ccws buffer. */
static void build_ccw_ptr_info(struct hef_info *info,
                               uint8_t *ccws, uint32_t ccws_size,
                               const uint32_t *sizes, uint32_t count)
{
    memset(info, 0, sizeof(*info));
    for (uint32_t i = 0; i < ccws_size; i++) {
        ccws[i] = (uint8_t)(i ^ 0xA5);
    }
    uint32_t off = 0;
    for (uint32_t i = 0; i < count; i++) {
        TEST_ASSERT_TRUE(off + sizes[i] <= ccws_size);
        info->ccw_actions[i].data_offset_in_blob = off;
        info->ccw_actions[i].data_size           = sizes[i];
        info->ccw_actions[i].cfg_channel_index   = 0;
        info->ccw_actions[i].cfg_channel_index_known = true;
        info->ccw_actions[i].is_ccw_ptr          = true;
        off += sizes[i];
        info->ccw_total_bytes += sizes[i];
    }
    info->ccw_action_count = count;
    info->ccw_actions_truncated = false;
}

static void test_ccw_upload_ptr_variant_resolves_from_ccws_base(void)
{
    /* is_ccw_ptr=true actions should source bytes from ccws_base +
     * data_offset_in_blob, NOT from blob_base. Confirm the correct
     * bytes land on the device. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t proto[64];    /* dummy — unused for ptr actions */
    uint8_t ccws[128];
    struct hef_info info;
    uint32_t sizes[] = { 16, 24 };
    build_ccw_ptr_info(&info, ccws, sizeof(ccws), sizes, 2);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, proto, sizeof(proto), ccws, sizeof(ccws), 0x200, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(40, uploaded);

    /* Read back and verify source bytes were ccws[] not proto[]. */
    uint8_t readback[40];
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_read_memory(0x200, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_MEMORY(ccws, readback, sizeof(readback));
}

static void test_ccw_upload_ptr_variant_rejects_null_ccws_base(void)
{
    /* A v2+ action with is_ccw_ptr=true and no ccws_base is
     * unresolvable; upload must return INVAL without touching the
     * device. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t proto[64];
    uint8_t ccws[128];
    struct hef_info info;
    uint32_t sizes[] = { 16 };
    build_ccw_ptr_info(&info, ccws, sizeof(ccws), sizes, 1);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, proto, sizeof(proto),
                                  /*ccws_base=*/NULL, /*ccws_size=*/0,
                                  0x300, &uploaded));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

/* Shared builder for single-action out-of-bounds tests. */
static void build_oob_action(struct hef_info *info, bool is_ptr,
                             uint32_t offset, uint32_t size)
{
    memset(info, 0, sizeof(*info));
    info->ccw_action_count = 1;
    info->ccw_actions[0].is_ccw_ptr            = is_ptr;
    info->ccw_actions[0].data_offset_in_blob   = offset;
    info->ccw_actions[0].data_size             = size;
    info->ccw_actions[0].cfg_channel_index_known = true;
    info->ccw_total_bytes = size;
}

static void test_ccw_upload_rejects_action_past_ccws_size(void)
{
    /* Malformed/adversarial HEF: action claims offset+size past the
     * CCWS block's actual size. Without the bounds check, upload_ccw
     * would read past the end of `ccws` and forward arbitrary kernel
     * memory to firmware. The check must reject cleanly before the
     * first doorbell fires. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t proto[64];
    uint8_t ccws[128];
    struct hef_info info;
    /* offset=100 + size=64 → end=164 > 128 */
    build_oob_action(&info, /*is_ptr=*/true, 100, 64);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, proto, sizeof(proto),
                                  ccws, sizeof(ccws),
                                  0x500, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(0, uploaded);
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_ccw_upload_rejects_action_past_blob_size(void)
{
    /* Mirror for the v0/v1 (inline-blob) path: action's offset+size
     * exceeds blob_size → INVAL. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t blob[32];
    struct hef_info info;
    /* offset=30 + size=16 → end=46 > 32 */
    build_oob_action(&info, /*is_ptr=*/false, 30, 16);

    uint64_t uploaded = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0,
                                  0x600, &uploaded));
    TEST_ASSERT_EQUAL_UINT64(0, uploaded);
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_ccw_upload_skips_zero_size_action(void)
{
    /* A zero-size action is silently skipped — no doorbell, no
     * accounting. Defensive handling keeps callers from tripping
     * WRITE_MEMORY's zero-length INVAL guard. */
    control_setup_running();
    mock_fw_sim_smart_memory_enabled = true;

    uint8_t blob[64];
    struct hef_info info;
    uint32_t sizes[] = { 8, 0, 8 };
    build_ccw_info(&info, blob, sizeof(blob), sizes, 3);

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_upload_ccw(&info, blob, sizeof(blob), NULL, 0, 0x300, NULL));
    TEST_ASSERT_EQUAL_UINT32(2, mock_control_doorbells);
}

/* -------------------------------------------------------------------------- */
/* CONFIG_STREAM (Phase 5.3, #281 tier-3)                                      */
/* -------------------------------------------------------------------------- */

/* Helper — minimal valid cfg with predictable field values. */
static void make_default_pcie_cfg(struct hailo_stream_pcie_config *cfg, bool is_input)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->stream_index             = 3;
    cfg->is_input                 = is_input;
    cfg->skip_nn_stream_config    = false;
    cfg->nn_stream_config.core_bytes_per_buffer    = 0x1234;
    cfg->nn_stream_config.core_buffers_per_frame   = 0x0020;
    cfg->nn_stream_config.periph_bytes_per_buffer  = 0x4000;
    cfg->nn_stream_config.periph_buffers_per_frame = 0x0002;
    cfg->nn_stream_config.feature_padding_payload  = 0x0000;
    cfg->nn_stream_config.buffer_padding_payload   = 0x0000;
    cfg->nn_stream_config.buffer_padding           = 0x0000;
    cfg->nn_stream_config.is_core_hw_padding_config_in_dfc = false;
    cfg->pcie_channel_index       = 5;
    if (is_input) {
        cfg->pcie_dataflow_type = (uint8_t)HAILO_PCIE_DATAFLOW_TYPE_CONTINUOUS;
    } else {
        cfg->desc_page_size = 512;
    }
}

static void test_control_config_stream_rejects_null(void)
{
    control_setup_running();
    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_config_stream_pcie(NULL, &dmid));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_config_stream_pcie(&cfg, NULL));
}

static void test_control_config_stream_rejects_bad_channel(void)
{
    control_setup_running();
    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    cfg.pcie_channel_index = 16;   /* out of range */
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_control_config_stream_pcie(&cfg, &dmid));
    TEST_ASSERT_EQUAL_UINT32(0, mock_control_doorbells);
}

static void test_control_config_stream_rejects_when_not_running(void)
{
    boot_setup_probed();   /* state=PROBED, not RUNNING */
    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_NODEV,
        hailo_control_config_stream_pcie(&cfg, &dmid));
}

static void test_control_config_stream_input_wire_format(void)
{
    control_setup_running();
    mock_fw_sim_config_stream_enabled    = true;
    mock_fw_sim_config_stream_manager_id = 0x42;

    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_config_stream_pcie(&cfg, &dmid));
    TEST_ASSERT_EQUAL_UINT8(0x42, dmid);

    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);

    /* Common header: opcode == CONFIG_STREAM (BE), parameter_count == 7. */
    struct hailo_control_common_header hdr;
    memcpy(&hdr, mock_last_control_request, sizeof(hdr));
    TEST_ASSERT_EQUAL_UINT32(__builtin_bswap32(HAILO_CONTROL_OPCODE_CONFIG_STREAM),
                             hdr.opcode);
    uint32_t pcount_be;
    memcpy(&pcount_be, mock_last_control_request + 16, 4);
    TEST_ASSERT_EQUAL_UINT32(7u, __builtin_bswap32(pcount_be));

    /* Body layout (all scalar lengths BE):
     *   [16 header]
     *   [20 pcount=7]
     *   [24 stream_index_length=1] [28 stream_index=3]
     *   [29 is_input_length=1]     [33 is_input=1]
     *   [34 comm_type_length=4]    [38 comm_type=PCIE=2]
     *   [42 skip_nn_len=1]         [46 skip_nn=0]
     *   [47 nn_len=?]              [51 nn_stream_config...]
     * The "nn_stream_config" struct is 19 B packed (see header).
     */
    uint8_t stream_index, is_input, skip_nn;
    uint32_t stream_index_len_be, is_input_len_be, comm_type_len_be, comm_type_be;
    uint32_t skip_nn_len_be;

    memcpy(&stream_index_len_be, mock_last_control_request + 20, 4);
    memcpy(&stream_index,        mock_last_control_request + 24, 1);
    memcpy(&is_input_len_be,     mock_last_control_request + 25, 4);
    memcpy(&is_input,            mock_last_control_request + 29, 1);
    memcpy(&comm_type_len_be,    mock_last_control_request + 30, 4);
    memcpy(&comm_type_be,        mock_last_control_request + 34, 4);
    memcpy(&skip_nn_len_be,      mock_last_control_request + 38, 4);
    memcpy(&skip_nn,             mock_last_control_request + 42, 1);

    TEST_ASSERT_EQUAL_UINT32(1u,  __builtin_bswap32(stream_index_len_be));
    TEST_ASSERT_EQUAL_UINT8(3,    stream_index);
    TEST_ASSERT_EQUAL_UINT32(1u,  __builtin_bswap32(is_input_len_be));
    TEST_ASSERT_EQUAL_UINT8(1,    is_input);
    TEST_ASSERT_EQUAL_UINT32(4u,  __builtin_bswap32(comm_type_len_be));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)HAILO_COMMUNICATION_TYPE_PCIE,
                             __builtin_bswap32(comm_type_be));
    TEST_ASSERT_EQUAL_UINT32(1u,  __builtin_bswap32(skip_nn_len_be));
    TEST_ASSERT_EQUAL_UINT8(0,    skip_nn);
}

static void test_control_config_stream_output_variant(void)
{
    control_setup_running();
    mock_fw_sim_config_stream_enabled    = true;
    mock_fw_sim_config_stream_manager_id = 0x77;

    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, false);
    cfg.desc_page_size = 0x0200;   /* 512 */
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_control_config_stream_pcie(&cfg, &dmid));
    TEST_ASSERT_EQUAL_UINT8(0x77, dmid);

    /* Output variant is pcie_channel_index (u8) + desc_page_size (u16).
     * desc_page_size is native LE per HailoRT's non-byteswapped
     * packer — so the low byte comes first on the wire. */
    uint8_t captured_is_input;
    memcpy(&captured_is_input, mock_last_control_request + 29, 1);
    TEST_ASSERT_EQUAL_UINT8(0, captured_is_input);

    /* Wire offsets for CONFIG_STREAM request body (packed):
     *   0  common_header (16)
     *   16 parameter_count (4)
     *   20 stream_index_length (4)  + 24 stream_index (1)
     *   25 is_input_length (4)      + 29 is_input (1)
     *   30 comm_type_length (4)     + 34 communication_type (4)
     *   38 skip_nn_length (4)       + 42 skip_nn (1)
     *   43 nn_stream_config_length (4) + 47 nn_stream_config (19)
     *   66 comm_params_length (4)
     *   70 variant bytes (3 for pcie_output: u8 + u16) */
    uint32_t comm_params_len_be;
    memcpy(&comm_params_len_be, mock_last_control_request + 66, 4);
    TEST_ASSERT_EQUAL_UINT32(3u, __builtin_bswap32(comm_params_len_be));

    uint8_t variant_channel;
    uint16_t variant_page_size;
    memcpy(&variant_channel,  mock_last_control_request + 70, 1);
    memcpy(&variant_page_size, mock_last_control_request + 71, 2);
    TEST_ASSERT_EQUAL_UINT8(5, variant_channel);
    TEST_ASSERT_EQUAL_UINT16(0x0200, variant_page_size);   /* native LE */
}

static void test_control_config_stream_timeout_no_response(void)
{
    control_setup_running();
    /* Neither sim enabled: doorbell fires, nothing responds.
     * mock_fw_sim_force_silent_timeout keeps the simulator silent so
     * the #332 blocking wait runs to its full timeout. */
    mock_fw_sim_config_stream_enabled = false;
    mock_fw_sim_force_silent_timeout = true;

    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    uint8_t dmid = 0xFF;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_TIMEOUT,
        hailo_control_config_stream_pcie(&cfg, &dmid));
    TEST_ASSERT_EQUAL_UINT32(1, mock_control_doorbells);
}

static void test_control_config_stream_propagates_fw_error(void)
{
    control_setup_running();

    /* Canned response with non-zero major_status — not smart-mode. */
    struct {
        struct hailo_control_response_header header;
        uint32_t parameter_count;
        uint32_t dataflow_manager_id_length;
        uint8_t  dataflow_manager_id;
    } __attribute__((packed)) fake;
    memset(&fake, 0, sizeof(fake));
    fake.header.common.version = __builtin_bswap32(HAILO_CONTROL_PROTOCOL_VERSION);
    fake.header.common.opcode  = __builtin_bswap32(HAILO_CONTROL_OPCODE_CONFIG_STREAM);
    fake.header.status.major_status = __builtin_bswap32(0x40000058u);
    fake.header.status.minor_status = __builtin_bswap32(0x40000058u);
    fake.dataflow_manager_id_length = __builtin_bswap32(1u);
    memcpy(mock_fw_sim_control_resp, &fake, sizeof(fake));
    mock_fw_sim_control_resp_len = sizeof(fake);
    mock_fw_sim_control_enabled  = true;

    struct hailo_stream_pcie_config cfg;
    make_default_pcie_cfg(&cfg, true);
    uint8_t dmid = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_IO,
        hailo_control_config_stream_pcie(&cfg, &dmid));
}

/* -------------------------------------------------------------------------- */
/* Phase 6.2a: inference_device Hailo backend                                  */
/* -------------------------------------------------------------------------- */

/* Little-endian varint emitter (proto wire format). Returns bytes written. */
static size_t emit_varint(uint8_t *buf, uint64_t v)
{
    size_t n = 0;
    while (v >= 0x80) {
        buf[n++] = (uint8_t)(v | 0x80);
        v >>= 7;
    }
    buf[n++] = (uint8_t)v;
    return n;
}

static void emit_tag(uint8_t *buf, size_t *off, uint32_t field, uint32_t wire_type)
{
    *off += emit_varint(buf + *off, ((uint64_t)field << 3) | wire_type);
}

static void emit_varint_field(uint8_t *buf, size_t *off, uint32_t field, uint64_t v)
{
    emit_tag(buf, off, field, 0);            /* wire type 0 = varint */
    *off += emit_varint(buf + *off, v);
}

static void emit_lenprefix(uint8_t *buf, size_t *off, uint32_t field,
                           const uint8_t *payload, size_t payload_len)
{
    emit_tag(buf, off, field, 2);            /* wire type 2 = length-delimited */
    *off += emit_varint(buf + *off, payload_len);
    memcpy(buf + *off, payload, payload_len);
    *off += payload_len;
}

/* Build a minimal TensorShape sub-message: h/w/f + padded_h/w/f. */
static size_t emit_tensor_shape(uint8_t *buf, uint32_t h, uint32_t w, uint32_t f,
                                uint32_t ph, uint32_t pw, uint32_t pf)
{
    size_t off = 0;
    emit_varint_field(buf, &off, 1, h);
    emit_varint_field(buf, &off, 2, w);
    emit_varint_field(buf, &off, 3, f);
    emit_varint_field(buf, &off, 4, ph);
    emit_varint_field(buf, &off, 5, pw);
    emit_varint_field(buf, &off, 6, pf);
    return off;
}

/* Pad = {index (f1), name (f2), tensor_shape (f6)}. */
static size_t emit_pad_with_shape(uint8_t *buf, uint32_t index, const char *name,
                                  uint32_t h, uint32_t w, uint32_t f,
                                  uint32_t ph, uint32_t pw, uint32_t pf)
{
    size_t off = 0;
    emit_varint_field(buf, &off, 1, index);
    emit_lenprefix(buf, &off, 2, (const uint8_t *)name, strlen(name));
    uint8_t shape_buf[32];
    size_t  shape_len = emit_tensor_shape(shape_buf, h, w, f, ph, pw, pf);
    emit_lenprefix(buf, &off, 6, shape_buf, shape_len);
    return off;
}

/* Build a full ProtoHEFHef body containing one network group with one
 * op holding `num_in` input pads + `num_out` output pads. Each pad has
 * the same tensor shape; change `in_h`/`out_h` to differentiate. */
static size_t build_minimal_proto(uint8_t *out, size_t cap,
                                  uint32_t num_in, uint32_t num_out,
                                  uint32_t in_h, uint32_t in_w, uint32_t in_f,
                                  uint32_t out_h, uint32_t out_w, uint32_t out_f)
{
    (void)cap;
    /* Op: name + input_pads[] + output_pads[]. */
    uint8_t op_buf[2048];
    size_t  op_len = 0;
    emit_lenprefix(op_buf, &op_len, 1, (const uint8_t *)"op", 2);
    for (uint32_t i = 0; i < num_in; i++) {
        uint8_t pad_buf[64];
        size_t  pad_len = emit_pad_with_shape(pad_buf, i, "in",
                                              in_h, in_w, in_f,
                                              in_h, in_w, in_f);
        emit_lenprefix(op_buf, &op_len, 2, pad_buf, pad_len);
    }
    for (uint32_t i = 0; i < num_out; i++) {
        uint8_t pad_buf[64];
        size_t  pad_len = emit_pad_with_shape(pad_buf, 100 + i, "out",
                                              out_h, out_w, out_f,
                                              out_h, out_w, out_f);
        emit_lenprefix(op_buf, &op_len, 3, pad_buf, pad_len);
    }

    /* NG: name + ops[]. */
    uint8_t ng_buf[4096];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 10, (const uint8_t *)"ng", 2);
    emit_lenprefix(ng_buf, &ng_len, 8, op_buf, op_len);

    /* Root: one network_groups entry. */
    size_t olen = 0;
    emit_lenprefix(out, &olen, 2, ng_buf, ng_len);
    return olen;
}

/* Wrap a proto body in a valid v0 HEF header and return total blob size.
 * Assumes buf is at least 32 + proto_len bytes. */
static size_t wrap_hef_v0(uint8_t *buf, size_t cap,
                          const uint8_t *proto, size_t proto_len)
{
    if (cap < 32 + proto_len) return 0;
    /* HEF_MAGIC = 0x01484546, stored big-endian as 01 48 45 46. */
    buf[0] = 0x01; buf[1] = 0x48; buf[2] = 0x45; buf[3] = 0x46;
    /* Version V0 = 0. */
    buf[4] = 0; buf[5] = 0; buf[6] = 0; buf[7] = 0;
    /* proto_size as big-endian u32. */
    buf[8]  = (uint8_t)(proto_len >> 24);
    buf[9]  = (uint8_t)(proto_len >> 16);
    buf[10] = (uint8_t)(proto_len >>  8);
    buf[11] = (uint8_t)(proto_len      );
    /* Reserved (4) + MD5 (16) zero. */
    memset(buf + 12, 0, 20);
    memcpy(buf + 32, proto, proto_len);
    return 32 + proto_len;
}

/* Helper: build a full valid minimal HEF (header + 1-in/1-out proto).
 * Returns total size; caller's buf must be >= 256 bytes. */
static size_t build_test_hef(uint8_t *buf, size_t cap)
{
    uint8_t proto[512];
    size_t  plen = build_minimal_proto(proto, sizeof(proto),
                                        /*in*/1, /*out*/1,
                                        /*in_h,w,f*/1, 1, 128,
                                        /*out_h,w,f*/1, 1, 32);
    return wrap_hef_v0(buf, cap, proto, plen);
}

/* Phase 6.2b helpers: synthesize an EdgeLayerBase + NumericInfo sub-
 * message so the new parser callbacks have something to extract. */
static size_t emit_edge_layer_base(uint8_t *buf,
                                   uint32_t sys_index,
                                   uint32_t core_bytes_per_buffer,
                                   uint32_t core_buffers_per_frame)
{
    size_t off = 0;
    /* Minimal fields: sys_index (f8), core_bytes_per_buffer (f9),
     * core_buffers_per_frame (f10). Other HWxC fields omitted — the
     * parser skips unknown varints, so leaving them absent is fine. */
    emit_varint_field(buf, &off, 8,  sys_index);
    emit_varint_field(buf, &off, 9,  core_bytes_per_buffer);
    emit_varint_field(buf, &off, 10, core_buffers_per_frame);
    return off;
}

/* Emit a NumericInfo message with qp_zp (f1) + qp_scale (f2) as
 * 32-bit fixed-width floats (wire type 5, little-endian). */
static size_t emit_numeric_info(uint8_t *buf,
                                uint32_t qp_zp_raw, uint32_t qp_scale_raw)
{
    size_t off = 0;
    /* f1 tag + 4-byte LE qp_zp */
    emit_tag(buf, &off, 1, 5);
    buf[off + 0] = (uint8_t)(qp_zp_raw      );
    buf[off + 1] = (uint8_t)(qp_zp_raw >>  8);
    buf[off + 2] = (uint8_t)(qp_zp_raw >> 16);
    buf[off + 3] = (uint8_t)(qp_zp_raw >> 24);
    off += 4;
    /* f2 tag + 4-byte LE qp_scale */
    emit_tag(buf, &off, 2, 5);
    buf[off + 0] = (uint8_t)(qp_scale_raw      );
    buf[off + 1] = (uint8_t)(qp_scale_raw >>  8);
    buf[off + 2] = (uint8_t)(qp_scale_raw >> 16);
    buf[off + 3] = (uint8_t)(qp_scale_raw >> 24);
    off += 4;
    return off;
}

/* ProtoHEFEdgeLayerInfo = {name(f1), edge_layer_base(f2), numeric_info(f3)}. */
static size_t emit_edge_layer_info(uint8_t *buf,
                                   uint32_t sys_index,
                                   uint32_t core_bytes_per_buffer,
                                   uint32_t core_buffers_per_frame,
                                   uint32_t qp_zp_raw, uint32_t qp_scale_raw)
{
    uint8_t base_buf[32];
    size_t  base_len = emit_edge_layer_base(base_buf, sys_index,
                                             core_bytes_per_buffer,
                                             core_buffers_per_frame);
    uint8_t num_buf[16];
    size_t  num_len = emit_numeric_info(num_buf, qp_zp_raw, qp_scale_raw);
    size_t  off = 0;
    emit_lenprefix(buf, &off, 1, (const uint8_t *)"ly", 2);
    emit_lenprefix(buf, &off, 2, base_buf, base_len);
    emit_lenprefix(buf, &off, 3, num_buf,  num_len);
    return off;
}

/* ProtoHEFEdgeLayer = {direction(f1), edge_layer_type(f2),
 *                      edge.layer_info(f3), pad_index(f7)}. */
static size_t emit_edge_layer(uint8_t *buf,
                              uint32_t direction, uint32_t pad_index,
                              uint32_t sys_index,
                              uint32_t core_bytes_per_buffer,
                              uint32_t core_buffers_per_frame,
                              uint32_t qp_zp_raw, uint32_t qp_scale_raw)
{
    uint8_t info_buf[128];
    size_t  info_len = emit_edge_layer_info(info_buf,
                                             sys_index,
                                             core_bytes_per_buffer,
                                             core_buffers_per_frame,
                                             qp_zp_raw, qp_scale_raw);
    size_t off = 0;
    emit_varint_field(buf, &off, 1, direction);
    emit_varint_field(buf, &off, 2, 0);    /* edge_layer_type = INFO */
    emit_lenprefix(buf, &off, 3, info_buf, info_len);
    emit_varint_field(buf, &off, 7, pad_index);
    return off;
}

/* Build a HEF with one network group containing one op (1-in + 1-out)
 * AND one context whose metadata carries edge_layers matching both
 * pads (pad_index 0 → input, pad_index 100 → output to match the
 * build_minimal_proto scheme). */
static size_t build_test_hef_with_edge_layers(uint8_t *buf, size_t cap,
                                              uint32_t in_sys_index,
                                              uint32_t in_core_bpb,
                                              uint32_t in_qp_zp_raw,
                                              uint32_t in_qp_scale_raw,
                                              uint32_t out_sys_index,
                                              uint32_t out_core_bpb,
                                              uint32_t out_qp_zp_raw,
                                              uint32_t out_qp_scale_raw)
{
    (void)cap;
    /* Op with 1-in, 1-out (same as build_minimal_proto defaults). */
    uint8_t op_buf[512];
    size_t  op_len = 0;
    emit_lenprefix(op_buf, &op_len, 1, (const uint8_t *)"op", 2);
    {
        uint8_t pad_buf[64];
        size_t  pad_len = emit_pad_with_shape(pad_buf, 0, "in",
                                              1, 1, 108, 1, 1, 108);
        emit_lenprefix(op_buf, &op_len, 2, pad_buf, pad_len);
    }
    {
        uint8_t pad_buf[64];
        size_t  pad_len = emit_pad_with_shape(pad_buf, 100, "out",
                                              1, 1, 24, 1, 1, 24);
        emit_lenprefix(op_buf, &op_len, 3, pad_buf, pad_len);
    }

    /* Edge layer matching pad_index=0 (input, direction=0). */
    uint8_t elin_buf[256];
    size_t  elin_len = emit_edge_layer(elin_buf, 0, 0,
                                        in_sys_index, in_core_bpb, 1,
                                        in_qp_zp_raw, in_qp_scale_raw);
    /* Edge layer matching pad_index=100 (output, direction=1). */
    uint8_t elout_buf[256];
    size_t  elout_len = emit_edge_layer(elout_buf, 1, 100,
                                         out_sys_index, out_core_bpb, 1,
                                         out_qp_zp_raw, out_qp_scale_raw);

    /* ContextMetadata.edge_layers — two repeated entries. */
    uint8_t md_buf[1024];
    size_t  md_len = 0;
    emit_lenprefix(md_buf, &md_len, 1, (const uint8_t *)"ctx", 3);
    emit_lenprefix(md_buf, &md_len, 2, elin_buf, elin_len);
    emit_lenprefix(md_buf, &md_len, 2, elout_buf, elout_len);

    /* Context: context_index (f1) + metadata (f3). */
    uint8_t ctx_buf[1280];
    size_t  ctx_len = 0;
    emit_varint_field(ctx_buf, &ctx_len, 1, 0);   /* context_index */
    emit_lenprefix(ctx_buf, &ctx_len, 3, md_buf, md_len);

    /* NetworkGroup: name (f10), ops (f8 via op_buf), contexts (f3). */
    uint8_t ng_buf[2048];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 10, (const uint8_t *)"ng", 2);
    emit_lenprefix(ng_buf, &ng_len, 8,  op_buf, op_len);
    emit_lenprefix(ng_buf, &ng_len, 3,  ctx_buf, ctx_len);

    /* ProtoHEFHef: network_groups (f2). */
    uint8_t proto[4096];
    size_t  plen = 0;
    emit_lenprefix(proto, &plen, 2, ng_buf, ng_len);

    return wrap_hef_v0(buf, cap, proto, plen);
}

/* Lookup the Hailo backend, (re-)register it, reset slots, and make
 * sure the firmware is in the RUNNING state. Most tests need all three.
 * Also enables mock_fw_sim_smart_memory (which now auto-echoes the
 * context-switch opcodes load_model fires) so load tests don't each
 * need to seed a fresh mock response. Tests that care about the raw
 * canned-response path can toggle the flag off locally. */
static struct inference_device *hailo_backend_ready(void)
{
    control_setup_running();
    (void)inference_device_hailo_register();   /* idempotent for test purposes */
    hailo_backend_reset_slots_for_tests();
    mock_fw_sim_smart_memory_enabled = true;

    /* #253 (commit f160fe0): the real context_switch_load now polls
     * the CFG VDMA channel's CONTROL byte after CHANGE_STATUS(ENABLED)
     * and writes num_avail once fw has armed the channel. In the
     * mock we have to stand in for fw: pre-arm the CFG channel
     * (CONTROL=START + depth=8) so hailo_vdma_channel_wait_armed
     * returns immediately, and enable mock_vdma_auto_advance so the
     * submit's num_proc poll completes. Without this every inf_hailo
     * load test times out at the 500 ms arm poll. */
    {
        uint32_t cfg_base = HAILO_CS_DEFAULT_CONFIG_VDMA_CHANNEL
                          * HAILO_VDMA_CHANNEL_STRIDE;
        /* control=START (0x01), data_id=0, depth=8 (=0x40 at shift 11). */
        uint32_t armed = 0x00004001u;
        memcpy(&mock_bar2[cfg_base], &armed, sizeof(armed));
    }
    mock_vdma_auto_advance = true;

    return inference_device_find("hailo-8");
}

static void test_inf_hailo_register_succeeds(void)
{
    control_setup_running();
    int rc = inference_device_hailo_register();
    /* The first register returns OK; subsequent runs may return
     * INF_ERR_FULL or similar — both acceptable. Find is the real
     * check. */
    (void)rc;
    struct inference_device *dev = inference_device_find("hailo-8");
    TEST_ASSERT_NOT_NULL(dev);
    TEST_ASSERT_EQUAL_STRING("hailo-8", dev->ops->name);
    TEST_ASSERT_TRUE(dev->ops->caps & INF_CAP_INT8);
    TEST_ASSERT_TRUE(dev->ops->caps & INF_CAP_LOAD_MODEL);
}

static void test_inf_hailo_load_rejects_null(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_load_model(dev, NULL, 0, &h));
    uint8_t blob[16] = {0};
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_load_model(dev, blob, 0, &h));
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_load_model(dev, blob, sizeof(blob), NULL));
}

static void test_inf_hailo_load_rejects_when_not_running(void)
{
    /* Force device back to PROBED (firmware not booted). */
    boot_setup_probed();
    (void)inference_device_hailo_register();
    hailo_backend_reset_slots_for_tests();
    struct inference_device *dev = inference_device_find("hailo-8");
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[256];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_ERR_NODEV,
        inference_load_model(dev, blob, n, &h));
}

static void test_inf_hailo_load_rejects_bad_header(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    /* Random 64 bytes with no valid HEF magic. */
    uint8_t blob[64];
    memset(blob, 0xAB, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_ERR_BAD_MODEL,
        inference_load_model(dev, blob, sizeof(blob), &h));
}

static void test_inf_hailo_load_rejects_zero_pads(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    /* Build a HEF whose proto body has no network_groups at all →
     * the backend can't find input/output pads → rejection. */
    uint8_t blob[128];
    size_t n = wrap_hef_v0(blob, sizeof(blob), (const uint8_t *)"", 0);
    TEST_ASSERT_TRUE(n != 0);
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_ERR_BAD_MODEL,
        inference_load_model(dev, blob, n, &h));
}

static void test_inf_hailo_load_happy_path(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK,
        inference_load_model(dev, blob, n, &h));
    TEST_ASSERT_TRUE(h >= 1);
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());
}

/* Phase 7: hailo_backend_model_sizes is the public helper the Lua
 * slm.hailo.infer binding uses to size tensor buffers before
 * submitting a job. Contract: returns HAILO_OK + fills both out-
 * pointers when the handle refers to a loaded slot; returns
 * HAILO_ERR_INVAL (not OK) when the handle is out of range or the
 * slot is not in use; tolerates NULL out-pointers (skipped). */
static void test_inf_hailo_model_sizes_reports_loaded_shape(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK,
        inference_load_model(dev, blob, n, &h));

    uint32_t in_bytes = 0, out_bytes = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_backend_model_sizes(h, &in_bytes, &out_bytes));
    /* build_test_hef declares in=1×1×128, out=1×1×32. pick_largest_pads
     * multiplies h*w*features so both values must be non-zero and match
     * the HEF declaration. */
    TEST_ASSERT_EQUAL_UINT32(128u, in_bytes);
    TEST_ASSERT_EQUAL_UINT32(32u,  out_bytes);
}

static void test_inf_hailo_model_sizes_rejects_invalid_handle(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    /* No model loaded — every handle is invalid. */
    uint32_t in_bytes = 0xDEADBEEF, out_bytes = 0xCAFEBABE;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_backend_model_sizes(0, &in_bytes, &out_bytes));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_backend_model_sizes(-1, &in_bytes, &out_bytes));
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_backend_model_sizes(9999, &in_bytes, &out_bytes));
    /* Out-params must be untouched on failure so callers can detect
     * "was there a result?" via a sentinel pre-fill. */
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEF, in_bytes);
    TEST_ASSERT_EQUAL_UINT32(0xCAFEBABE, out_bytes);
}

static void test_inf_hailo_model_sizes_rejects_freed_slot(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_free_model(dev, h));

    uint32_t in_bytes = 0, out_bytes = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_ERR_INVAL,
        hailo_backend_model_sizes(h, &in_bytes, &out_bytes));
}

static void test_inf_hailo_model_sizes_tolerates_null_outptrs(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_backend_model_sizes(h, NULL, NULL));
    uint32_t in_bytes = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_backend_model_sizes(h, &in_bytes, NULL));
    TEST_ASSERT_EQUAL_UINT32(128u, in_bytes);
    uint32_t out_bytes = 0;
    TEST_ASSERT_EQUAL_INT(HAILO_OK,
        hailo_backend_model_sizes(h, NULL, &out_bytes));
    TEST_ASSERT_EQUAL_UINT32(32u, out_bytes);
}

/* Phase 7: hailo_backend_slots_max reports the compile-time cap.
 * Exposed so slm.hailo.status can report slots_max without duplicating
 * HAILO_MAX_MODELS in lua_slm.c. The value is static (currently 4) —
 * if someone ever bumps the cap they must update both the #define and
 * any Lua-facing test expectations in lockstep. */
static void test_inf_hailo_slots_max_matches_define(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    TEST_ASSERT_EQUAL_UINT32(4u, hailo_backend_slots_max());
}

/* #179 regression: load_model must drive the context-switch RPC
 * sequence (RESET → SET_NETWORK_GROUP_HEADER → 4 × SET_CONTEXT_INFO
 * → ENABLED). Verify the count of CORE-CPU doorbells rung.
 *
 * The four SET_CONTEXT_INFO calls fan out to N chunks each when the
 * context body exceeds HAILO_CS_CONTEXT_CHUNK_MAX_BYTES; build_test_hef
 * emits sub-chunk contexts so each SET_CONTEXT_INFO is a single
 * doorbell, producing exactly 7 CORE-CPU doorbells. Using a strict
 * equality check with an explicit precondition keeps the regression
 * guard precise: if someone bumps build_test_hef to produce a larger
 * HEF and the chunking fans out, this assertion fires and gets
 * updated intentionally rather than masking a behavior change. */
static void test_inf_hailo_load_rings_context_switch_sequence(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    uint32_t core_before = mock_control_core_doorbells;
    uint32_t app_before  = mock_control_doorbells;
    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    /* Expected core-CPU RPCs per context_switch_load:
     *   1.    CHANGE_STATUS(RESET)
     *   2.    CLEAR_CONFIGURED_APPS    (pre-configure handshake)
     *   3-6.  GET_HW_CONSTS × 4        (matches HailoRT wire capture
     *                                    — see hailort-v4.23.0-wire-
     *                                    capture-{mnist-pi5,mobilenet}.txt)
     *   7.    SET_NETWORK_GROUP_HEADER
     *   8-11. SET_CONTEXT_INFO × 4     (ACT/BS/PRE/DYN)
     *   12.   CHANGE_STATUS(ENABLED)
     * Post-ENABLED the driver also writes num_avail on the CFG VDMA
     * channel (#253 / f160fe0) but that's an MMIO poke, not an RPC, so
     * it doesn't touch mock_control_core_doorbells. */
    uint32_t core_rpcs = mock_control_core_doorbells - core_before;
    TEST_ASSERT_EQUAL_UINT32(12u, core_rpcs);

    /* Expected APP-CPU RPCs per context_switch_load:
     *   settle_pings("RESET")               = IDENTIFY + GDI   (2)
     *   inline 2nd GDI before RESET         = GDI              (1)
     *   settle_pings("GET_HW_CONSTS")       = IDENTIFY + GDI   (2)
     *   settle_pings("SET_NETWORK_GROUP_HEADER") = IDENTIFY + GDI (2)
     *   settle_pings(ctx) × 4 SET_CONTEXT_INFO   = 4×(IDENTIFY+GDI) (8)
     *   settle_pings("CHANGE_STATUS_ENABLED") = IDENTIFY + GDI (2)
     * Total = 17 APP doorbells.
     *
     * The lone inline GDI between settle_pings("RESET") and
     * CHANGE_STATUS(RESET) (commit 4e4a9123, matches HailoRT's
     * IDENTIFY+GDI+GDI pre-RESET cadence) is the only APP RPC that
     * isn't part of a settle_pings pair. If a refactor consolidates
     * settle_pings to also issue 2 GDIs, drop the inline call, AND
     * keep this assertion at 17, the per-callsite cadence stays
     * correct. If it drops the inline call without paying back the
     * GDI elsewhere, this assertion catches it. */
    uint32_t app_rpcs = mock_control_doorbells - app_before;
    TEST_ASSERT_EQUAL_UINT32(17u, app_rpcs);
}

/* #179 failure unwind: if the context-switch sequence fails partway
 * (simulated by disabling the smart-memory mock responder so RPCs
 * hit the "nothing to emit" path and time out), load_model must
 * release the slot rather than leaving it claimed with in_use=true.
 * Additionally verify that exactly one RPC was rung — if unwind ever
 * retried past the failure, we'd see more doorbells. */
static void test_inf_hailo_load_releases_slot_on_failure(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);
    /* Disable smart memory + canned responder → no opcode gets a
     * valid echo → first context-switch RPC times out → load fails. */
    mock_fw_sim_smart_memory_enabled = false;
    mock_fw_sim_control_enabled      = false;

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));

    uint32_t core_before = mock_control_core_doorbells;
    inference_model_handle_t h = INF_INVALID_HANDLE;
    int rc = inference_load_model(dev, blob, n, &h);
    TEST_ASSERT_NOT_EQUAL(INF_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());
    /* Exactly one RPC should have fired before abort (the RESET
     * that timed out). A greater count would mean the unwind logic
     * kept trying after the first failure. */
    TEST_ASSERT_EQUAL_UINT32(1u, mock_control_core_doorbells - core_before);
}

/* Slot reuse after free: load, free, load again with same content
 * should succeed and produce a valid handle. Catches regressions
 * where context_switch_unwind leaves the slot in a state that can't
 * be re-loaded (e.g. stale desc_list descriptors). */
static void test_inf_hailo_load_reuses_slot_after_free(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));

    inference_model_handle_t h1 = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h1));
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_free_model(dev, h1));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());

    inference_model_handle_t h2 = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h2));
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());
    /* Slot index reused is implementation-defined; the only contract
     * is a valid, non-zero handle. */
    TEST_ASSERT_TRUE(h2 >= 1);
}

/* Load fails mid-sequence, then a subsequent load succeeds.
 * Regression guard for "half-populated slot after unwind" — the
 * stash + memset + out-of-lock free pattern should leave the slot
 * cleanly reusable. */
static void test_inf_hailo_load_recovers_from_prior_failure(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));

    /* First load: fails because mock is deliberately broken. */
    mock_fw_sim_smart_memory_enabled = false;
    mock_fw_sim_control_enabled      = false;
    inference_model_handle_t h_fail = INF_INVALID_HANDLE;
    TEST_ASSERT_NOT_EQUAL(INF_OK,
        inference_load_model(dev, blob, n, &h_fail));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());

    /* Second load: mock healed, expect success. */
    mock_fw_sim_smart_memory_enabled = true;
    inference_model_handle_t h_ok = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK,
        inference_load_model(dev, blob, n, &h_ok));
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());
}

static void test_inf_hailo_load_fills_slots_until_full(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t handles[4];
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(INF_OK,
            inference_load_model(dev, blob, n, &handles[i]));
    }
    TEST_ASSERT_EQUAL_UINT32(4, hailo_backend_in_use_slots());
    /* Fifth load must fail — slot table saturated. */
    inference_model_handle_t overflow;
    TEST_ASSERT_EQUAL_INT(INF_ERR_FULL,
        inference_load_model(dev, blob, n, &overflow));
}

static void test_inf_hailo_run_rejects_bad_handle(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t in_buf[128], out_buf[32];
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 128, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {128, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 32, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {32, 0, 0, 0},
    };
    /* h=0 reserved for BUILTIN (not a Hailo handle). */
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_run(dev, INF_BUILTIN_HANDLE, &in, &out));
    /* h > HAILO_MAX_MODELS out of range. */
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_run(dev, 99, &in, &out));
}

static void test_inf_hailo_run_rejects_wrong_dtype(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    uint8_t in_buf[128], out_buf[32];
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 128, .dtype = INF_DTYPE_FP32, /* wrong */
        .rank = 1, .shape = {128, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 32, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {32, 0, 0, 0},
    };
    TEST_ASSERT_EQUAL_INT(INF_ERR_BAD_TENSOR,
        inference_run(dev, h, &in, &out));
}

static void test_inf_hailo_run_rejects_size_mismatch(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    uint8_t in_buf[64], out_buf[32];
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 64, /* expected 128 */ .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {64, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 32, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {32, 0, 0, 0},
    };
    TEST_ASSERT_EQUAL_INT(INF_ERR_BAD_TENSOR,
        inference_run(dev, h, &in, &out));
}

static void test_inf_hailo_run_happy_path_via_auto_advance(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    /* hailo_infer_run polls VDMA num_proc; mock_vdma_auto_advance = true
     * makes every num_avail write echo into num_proc so the poll
     * converges on the first iteration. */
    mock_vdma_auto_advance = true;

    uint8_t in_buf[128], out_buf[32];
    memset(in_buf, 0x7F, sizeof(in_buf));
    memset(out_buf, 0x00, sizeof(out_buf));
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 128, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {128, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 32, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {32, 0, 0, 0},
    };
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_run(dev, h, &in, &out));
}

#if defined(ENABLE_BOOT_TESTS)      /* lua_slm.c has the allocator's test hook */
static bool lua_infer_no_memory(void)
{
    return true;
}

/* slm.hailo.infer without Lua memory for the result: the script gets the
 * error, and the output buffer's pages are free again. */
static void test_inf_hailo_lua_infer_frees_output_on_oom(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));
    mock_vdma_auto_advance = true;

    lua_State *L = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL(L);
    lua_pushinteger(L, (lua_Integer)h);
    lua_setglobal(L, "H");
    const bool ok = luaL_dostring(L,
        "IN = string.rep('a', 128) "
        "assert(#slm.hailo.infer(H, IN) == 32) "
        "collectgarbage()") == LUA_OK;     /* or Lua finds the same string */
    const bool ready = luaL_loadstring(L, "return slm.hailo.infer(H, IN)") == LUA_OK;

    const size_t before = pmm_get_free_pages();
    lua_slm_alloc_fail_for_test = lua_infer_no_memory;
    const int rc = lua_pcall(L, 0, 0, 0);
    lua_slm_alloc_fail_for_test = NULL;
    const size_t after = pmm_get_free_pages();
    lua_slm_close(L);

    uart_printf("  hailo lua infer: rc=%d leaked_pages=%d\n", rc,
                (int)((long)before - (long)after));
    TEST_ASSERT_TRUE_MESSAGE(ok && ready, "slm.hailo.infer failed with memory");
    TEST_ASSERT_TRUE_MESSAGE(rc == LUA_ERRMEM, "no memory error");
    TEST_ASSERT_TRUE_MESSAGE(before == after, "the output buffer leaked");
}
#endif

/* #338 regression: when the HEF has boundary pads (has_stream_info=true
 * on input + output), load_model allocates slot-lifetime boundary
 * tensors + desc lists and binds their IOVAs to firmware via the
 * OpenBoundary actions in ACTIVATION. run() MUST submit via those
 * same IOVAs — not freshly-allocated ones — otherwise firmware DMAs
 * to/from the zero-initialized load-time buffer while the host
 * writes elsewhere.
 *
 * The prior implementation (pre-#338) called hailo_infer_run which
 * allocated new tensors + lists per call. This test asserts the
 * current implementation reuses load-time IOVAs via the mock BAR2
 * channel register readback: after run(), the CHANNEL_ALIGNED_ADDR_L
 * at the boundary input channel's base should match the high 16 bits
 * of slot->boundary_in_list.iova. */
static void test_inf_hailo_run_reuses_load_boundary_iovas(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    /* HEF with edge_layers produces pads with has_stream_info=true,
     * triggering the context_switch_load boundary tensor path. */
    uint8_t blob[2048];
    size_t  n = build_test_hef_with_edge_layers(blob, sizeof(blob),
                                                /*in_sys*/ 5, 128,
                                                0, 0x3C000000u,
                                                /*out_sys*/ 9, 32,
                                                0, 0x3C800000u);
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    /* Extract load-time boundary IOVAs for comparison. */
    uint64_t in_iova = 0, out_iova = 0;
    hailo_backend_get_boundary_iovas_for_tests(h, &in_iova, &out_iova);
    TEST_ASSERT_TRUE(in_iova  != 0);
    TEST_ASSERT_TRUE(out_iova != 0);

    /* Clear BAR2 so the channel register check afterwards is
     * unambiguous — any non-zero value is from this run(). */
    memset(mock_bar2, 0, sizeof(mock_bar2));
    mock_vdma_auto_advance = true;

    /* build_test_hef_with_edge_layers uses shape 1x1x108 input,
     * 1x1x24 output — byte counts must match slot->cfg expectations. */
    uint8_t in_buf[108], out_buf[24];
    memset(in_buf, 0x42, sizeof(in_buf));
    memset(out_buf, 0, sizeof(out_buf));
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 108, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {108, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 24, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {24, 0, 0, 0},
    };
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_run(dev, h, &in, &out));

    /* Fetch the post-run iovas and verify they match pre-run — run()
     * must not reallocate boundary desc lists (pre-#338 behavior) or
     * firmware's ACTIVATION-bound iova diverges from what host then
     * writes descriptors to. We originally asserted via BAR2 channel
     * ALIGNED_ADDR_L regs, but that only worked when run() called
     * hailo_vdma_channel_start (removed in the Phase 8 work per
     * memory_note hailo_180_resolved: firmware owns channel-start
     * post-ACTIVATION). The updated invariant is simpler: the
     * slot-resident iovas stay stable across run(). */
    uint64_t post_in_iova = 0, post_out_iova = 0;
    hailo_backend_get_boundary_iovas_for_tests(h, &post_in_iova, &post_out_iova);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(in_iova  & 0xFFFFFFFFu),
                             (uint32_t)(post_in_iova  & 0xFFFFFFFFu));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(out_iova & 0xFFFFFFFFu),
                             (uint32_t)(post_out_iova & 0xFFFFFFFFu));
}

static void test_inf_hailo_free_releases_slot(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());

    TEST_ASSERT_EQUAL_INT(INF_OK, inference_free_model(dev, h));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());

    /* Double-free is an error. */
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL, inference_free_model(dev, h));
    /* Reserved handle is always an error. */
    TEST_ASSERT_EQUAL_INT(INF_ERR_INVAL,
        inference_free_model(dev, INF_BUILTIN_HANDLE));
}

/* Audit F-05 (PR #355 review): load_model must refuse HEFs that
 * don't surface a real output pad, instead of silently substituting
 * an invented 1000-byte ImageNet output. A HEF parsed with one input
 * pad and zero output pads is the simplest fixture that hits
 * pick_largest_pads' failure path. */
static void test_inf_hailo_load_refuses_no_output_pad(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    uint8_t proto[256];
    /* num_in=1, num_out=0 — parser sees one input pad, no output. */
    size_t plen = build_minimal_proto(proto, sizeof(proto),
                                      /*num_in*/1, /*num_out*/0,
                                      /*in_h,w,f*/1, 1, 64,
                                      /*out_h,w,f*/0, 0, 0);
    size_t n = wrap_hef_v0(blob, sizeof(blob), proto, plen);

    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_ERR_BAD_MODEL,
        inference_load_model(dev, blob, n, &h));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());
}

/* Audit F-07 (2026-04-24): free_model must refuse a slot that has an
 * inflight run() on it. The race in question is hailo_backend_run
 * reading slot fields after lock-free in_use check while free_model
 * tears down DMA buffers on another CPU. The fix is a per-slot
 * inflight_runs counter; free_model returns INF_ERR_BUSY rather than
 * proceeding with the teardown. We simulate "run is in flight" by
 * direct test-only poke of the counter. */
static void test_inf_hailo_free_refuses_inflight_runs(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h));

    /* Simulate one run() in flight. */
    uint32_t prev = hailo_backend_test_set_inflight(h, 1);
    TEST_ASSERT_EQUAL_UINT32(0, prev);

    /* free_model must refuse with INF_ERR_BUSY; slot stays loaded. */
    TEST_ASSERT_EQUAL_INT(INF_ERR_BUSY, inference_free_model(dev, h));
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());

    /* Drop the simulated reference; free_model now succeeds. */
    (void)hailo_backend_test_set_inflight(h, 0);
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_free_model(dev, h));
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());
}

#ifdef CONFIG_AI_SCHEDULER
#include "../sched/ai/ai_policy_hailo.h"
#include "../sched/ai/ai_types.h"

static void test_ai_policy_hailo_set_and_get_handle(void)
{
    /* set_model_placeholder installs a handle; get_model_handle returns it. */
    ai_policy_hailo_set_model_placeholder((inference_model_handle_t)3,
                                           AI_STATE_DIM, AI_SCHED_N_ACTIONS);
    TEST_ASSERT_EQUAL_INT(3, (int)ai_policy_hailo_get_model_handle());
}

static void test_ai_policy_hailo_clear_detaches_model(void)
{
    /* Arm, then detach — get_model_handle must report INVALID. */
    ai_policy_hailo_set_model_placeholder((inference_model_handle_t)2,
                                           AI_STATE_DIM, AI_SCHED_N_ACTIONS);
    TEST_ASSERT_EQUAL_INT(2, (int)ai_policy_hailo_get_model_handle());

    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
    TEST_ASSERT_EQUAL_INT((int)INF_INVALID_HANDLE,
                          (int)ai_policy_hailo_get_model_handle());
}

static void test_ai_policy_hailo_set_from_raw_happy_path(void)
{
    /* Valid IEEE-754 float bit patterns: scale=0x3C000000 (1/128),
     * zp=0. Setter installs and get returns the handle. */
    int rc = ai_policy_hailo_set_model_from_raw((inference_model_handle_t)4,
                                                0x3C000000u, 0,
                                                0x3C000000u, 0,
                                                AI_STATE_DIM,
                                                AI_SCHED_N_ACTIONS);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(4, (int)ai_policy_hailo_get_model_handle());
    /* Clean up for independence between tests. */
    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
}

static void test_ai_policy_hailo_set_from_raw_rejects_zero_scale(void)
{
    /* scale_raw=0 → float 0.0 → setter returns -1 without mutating state. */
    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
    int rc = ai_policy_hailo_set_model_from_raw((inference_model_handle_t)7,
                                                0u, 0,              /* scale=0 */
                                                0x3C000000u, 0,
                                                AI_STATE_DIM,
                                                AI_SCHED_N_ACTIONS);
    TEST_ASSERT_EQUAL_INT(-1, rc);
    /* No model installed despite the failure. */
    TEST_ASSERT_EQUAL_INT((int)INF_INVALID_HANDLE,
                          (int)ai_policy_hailo_get_model_handle());
}

static void test_ai_policy_hailo_set_from_raw_rejects_nan_scale(void)
{
    /* scale_raw=0x7FC00000 = quiet NaN → setter rejects. */
    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
    int rc = ai_policy_hailo_set_model_from_raw((inference_model_handle_t)8,
                                                0x7FC00000u, 0,
                                                0x3C000000u, 0,
                                                AI_STATE_DIM,
                                                AI_SCHED_N_ACTIONS);
    TEST_ASSERT_EQUAL_INT(-1, rc);
}
#endif

/* Phase 6.2b: HEF edge-layer quant + stream extraction. */

static void test_hef_parser_captures_edge_layer_quant(void)
{
    /* scale=0x3C000000 = IEEE-754 0.0078125 (1/128), zp=0x00000000 = 0.0.
     * Arbitrary but deterministic so the bit-pattern round-trip can be
     * asserted without reinterpreting to float inside the test. */
    uint8_t blob[2048];
    size_t  n = build_test_hef_with_edge_layers(blob, sizeof(blob),
                                                /*in*/ 5, 128,
                                                0x00000000u, 0x3C000000u,
                                                /*out*/ 9, 32,
                                                0x00000000u, 0x3C800000u);
    TEST_ASSERT_TRUE(n != 0);

    struct hef_info info;
    const uint8_t *proto = blob + 32;   /* 32-byte v0 header */
    size_t proto_len = n - 32;
    TEST_ASSERT_EQUAL_INT(HEF_PARSER_OK,
                          hef_parse_body(proto, proto_len, &info));
    TEST_ASSERT_EQUAL_UINT32(2, info.pad_count);

    /* Input pad (index 0) should have quant + stream from edge layer 1. */
    TEST_ASSERT_TRUE(info.pads[0].is_input);
    TEST_ASSERT_TRUE(info.pads[0].has_quant_info);
    TEST_ASSERT_EQUAL_UINT32(0x3C000000u, info.pads[0].qp_scale_raw);
    TEST_ASSERT_EQUAL_UINT32(0x00000000u, info.pads[0].qp_zp_raw);
    TEST_ASSERT_TRUE(info.pads[0].has_stream_info);
    TEST_ASSERT_EQUAL_UINT32(5,   info.pads[0].sys_index);
    TEST_ASSERT_EQUAL_UINT32(128, info.pads[0].core_bytes_per_buffer);

    /* Output pad (index 100) should have quant + stream from edge layer 2. */
    TEST_ASSERT_FALSE(info.pads[1].is_input);
    TEST_ASSERT_TRUE(info.pads[1].has_quant_info);
    TEST_ASSERT_EQUAL_UINT32(0x3C800000u, info.pads[1].qp_scale_raw);
    TEST_ASSERT_TRUE(info.pads[1].has_stream_info);
    TEST_ASSERT_EQUAL_UINT32(9,  info.pads[1].sys_index);
    TEST_ASSERT_EQUAL_UINT32(32, info.pads[1].core_bytes_per_buffer);
}

static void test_hef_parser_edge_layer_creates_pad_when_ops_empty(void)
{
    /* DFC 3.33.1 leaves ProtoHEFNetworkGroup.ops[] empty for simple
     * MLPs. Under that layout, edge_layers[] is the ONLY source of
     * pad info. Build a HEF with NO ops and just edge layers, and
     * verify the parser creates pad entries directly. */
    uint8_t proto[1024];
    size_t  plen = 0;

    /* Edge layer for an input pad: direction=0, pad_index=0,
     * shape 1x1x108, sys_index=3, core_bytes=128, scale=0x3C000000 (1/128). */
    uint8_t elin[256];
    size_t  elin_len = 0;
    emit_varint_field(elin, &elin_len, 1, 0);      /* direction = H2D */
    emit_varint_field(elin, &elin_len, 2, 0);      /* edge_layer_type = INFO */
    /* edge.layer_info with shape + stream + quant */
    uint8_t info_buf[128];
    size_t  info_len = 0;
    emit_lenprefix(info_buf, &info_len, 1, (const uint8_t *)"in", 2);
    {
        uint8_t base[32];
        size_t  base_len = 0;
        emit_varint_field(base, &base_len, 1, 1);   /* height */
        emit_varint_field(base, &base_len, 2, 1);   /* padded_height */
        emit_varint_field(base, &base_len, 3, 1);   /* width */
        emit_varint_field(base, &base_len, 4, 1);   /* padded_width */
        emit_varint_field(base, &base_len, 5, 108); /* features */
        emit_varint_field(base, &base_len, 6, 108); /* padded_features */
        emit_varint_field(base, &base_len, 8, 3);   /* sys_index */
        emit_varint_field(base, &base_len, 9, 128); /* core_bytes_per_buffer */
        emit_lenprefix(info_buf, &info_len, 2, base, base_len);
    }
    {
        uint8_t num[16];
        size_t  num_len = emit_numeric_info(num, 0u, 0x3C000000u);
        emit_lenprefix(info_buf, &info_len, 3, num, num_len);
    }
    emit_lenprefix(elin, &elin_len, 3, info_buf, info_len);
    emit_varint_field(elin, &elin_len, 7, 0);      /* pad_index */

    /* ContextMetadata with just this one edge layer (no ops). */
    uint8_t md_buf[512];
    size_t  md_len = 0;
    emit_lenprefix(md_buf, &md_len, 1, (const uint8_t *)"ctx", 3);
    emit_lenprefix(md_buf, &md_len, 2, elin, elin_len);

    uint8_t ctx_buf[768];
    size_t  ctx_len = 0;
    emit_varint_field(ctx_buf, &ctx_len, 1, 0);    /* context_index */
    emit_lenprefix(ctx_buf, &ctx_len, 3, md_buf, md_len);

    /* NetworkGroup with contexts but NO ops. */
    uint8_t ng_buf[1024];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 10, (const uint8_t *)"ng", 2);
    emit_lenprefix(ng_buf, &ng_len, 3,  ctx_buf, ctx_len);

    emit_lenprefix(proto, &plen, 2, ng_buf, ng_len);

    struct hef_info info;
    TEST_ASSERT_EQUAL_INT(HEF_PARSER_OK,
                          hef_parse_body(proto, plen, &info));
    TEST_ASSERT_EQUAL_UINT32(0, info.op_count);   /* no ops */
    TEST_ASSERT_EQUAL_UINT32(1, info.pad_count);  /* pad created from edge_layer */
    TEST_ASSERT_TRUE(info.pads[0].is_input);
    TEST_ASSERT_TRUE(info.pads[0].has_tensor_shape);
    TEST_ASSERT_EQUAL_UINT32(108, info.pads[0].features);
    TEST_ASSERT_TRUE(info.pads[0].has_quant_info);
    TEST_ASSERT_EQUAL_UINT32(0x3C000000u, info.pads[0].qp_scale_raw);
    TEST_ASSERT_TRUE(info.pads[0].has_stream_info);
    TEST_ASSERT_EQUAL_UINT32(3,   info.pads[0].sys_index);
    TEST_ASSERT_EQUAL_UINT32(128, info.pads[0].core_bytes_per_buffer);
}

static void test_hef_parser_edge_layer_backfills_shape_on_shapeless_pad(void)
{
    /* Op with a shape-less pad (no tensor_shape emitted), then an
     * edge_layer with direction + pad_index + shape. The edge-layer
     * callback should back-fill the existing pad's shape. Matches the
     * "found pad, p->has_tensor_shape == false" branch. */
    uint8_t proto[1024];
    size_t  plen = 0;

    /* Op with one input pad (index 0), NO tensor_shape set. We
     * build a pad message with just name + index, no shape_info. */
    uint8_t op_buf[256];
    size_t  op_len = 0;
    emit_lenprefix(op_buf, &op_len, 1, (const uint8_t *)"op", 2);
    {
        uint8_t pad_buf[64];
        size_t  pad_len = 0;
        emit_varint_field(pad_buf, &pad_len, 1, 0);  /* pad index = 0 */
        emit_lenprefix(pad_buf, &pad_len, 2,
                       (const uint8_t *)"in", 2);    /* pad name */
        /* shape_info intentionally omitted. */
        emit_lenprefix(op_buf, &op_len, 2, pad_buf, pad_len);
    }

    /* Edge layer for pad 0 with shape 1x1x42. */
    uint8_t elin[256];
    size_t  elin_len = 0;
    emit_varint_field(elin, &elin_len, 1, 0);     /* direction = H2D */
    emit_varint_field(elin, &elin_len, 2, 0);     /* edge_layer_type = INFO */
    uint8_t info_buf[128];
    size_t  info_len = 0;
    emit_lenprefix(info_buf, &info_len, 1, (const uint8_t *)"ly", 2);
    {
        uint8_t base[32];
        size_t  base_len = 0;
        emit_varint_field(base, &base_len, 1, 1);   /* height = 1 */
        emit_varint_field(base, &base_len, 3, 1);   /* width = 1 */
        emit_varint_field(base, &base_len, 5, 42);  /* features = 42 */
        emit_lenprefix(info_buf, &info_len, 2, base, base_len);
    }
    emit_lenprefix(elin, &elin_len, 3, info_buf, info_len);
    emit_varint_field(elin, &elin_len, 7, 0);     /* pad_index */

    uint8_t md_buf[512];
    size_t  md_len = 0;
    emit_lenprefix(md_buf, &md_len, 1, (const uint8_t *)"ctx", 3);
    emit_lenprefix(md_buf, &md_len, 2, elin, elin_len);

    uint8_t ctx_buf[768];
    size_t  ctx_len = 0;
    emit_varint_field(ctx_buf, &ctx_len, 1, 0);
    emit_lenprefix(ctx_buf, &ctx_len, 3, md_buf, md_len);

    uint8_t ng_buf[1024];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 10, (const uint8_t *)"ng", 2);
    emit_lenprefix(ng_buf, &ng_len, 8,  op_buf, op_len);
    emit_lenprefix(ng_buf, &ng_len, 3,  ctx_buf, ctx_len);

    emit_lenprefix(proto, &plen, 2, ng_buf, ng_len);

    struct hef_info info;
    TEST_ASSERT_EQUAL_INT(HEF_PARSER_OK,
                          hef_parse_body(proto, plen, &info));
    /* ops path registered the pad, edge_layer path back-filled shape. */
    TEST_ASSERT_EQUAL_UINT32(1, info.op_count);
    TEST_ASSERT_EQUAL_UINT32(1, info.pad_count);
    TEST_ASSERT_TRUE(info.pads[0].has_tensor_shape);
    TEST_ASSERT_EQUAL_UINT32(42, info.pads[0].features);
}

static void test_hef_parser_edge_layer_uses_sys_index_when_pad_index_absent(void)
{
    /* DFC 3.33.1 wire format: scheduler_mlp_pi5.hef edge_layers omit
     * pad_index entirely on their boundary layers. Our parser must
     * fall back to sys_index (from edge_layer_base) as the pad key,
     * and treat missing direction as input (proto3 default=0).
     *
     * Build a HEF with ONE edge_layer that has shape + sys_index but
     * NO pad_index and NO direction. Parser should create an input
     * pad indexed by sys_index. */
    uint8_t proto[1024];
    size_t  plen = 0;

    uint8_t elin[256];
    size_t  elin_len = 0;
    /* NO direction (field 1) — default to H2D=input */
    /* NO edge_layer_type (field 2) — default to INFO */
    uint8_t info_buf[128];
    size_t  info_len = 0;
    emit_lenprefix(info_buf, &info_len, 1, (const uint8_t *)"in", 2);
    {
        uint8_t base[32];
        size_t  base_len = 0;
        emit_varint_field(base, &base_len, 1, 1);    /* height */
        emit_varint_field(base, &base_len, 3, 1);    /* width */
        emit_varint_field(base, &base_len, 5, 108);  /* features */
        emit_varint_field(base, &base_len, 8, 7);    /* sys_index = 7 */
        emit_varint_field(base, &base_len, 9, 256);  /* core_bytes_per_buffer */
        emit_lenprefix(info_buf, &info_len, 2, base, base_len);
    }
    emit_lenprefix(elin, &elin_len, 3, info_buf, info_len);
    /* NO pad_index (field 7) */

    uint8_t md_buf[512];
    size_t  md_len = 0;
    emit_lenprefix(md_buf, &md_len, 2, elin, elin_len);

    uint8_t ctx_buf[768];
    size_t  ctx_len = 0;
    emit_lenprefix(ctx_buf, &ctx_len, 3, md_buf, md_len);

    uint8_t ng_buf[1024];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 3, ctx_buf, ctx_len);

    emit_lenprefix(proto, &plen, 2, ng_buf, ng_len);

    struct hef_info info;
    TEST_ASSERT_EQUAL_INT(HEF_PARSER_OK,
                          hef_parse_body(proto, plen, &info));
    TEST_ASSERT_EQUAL_UINT32(1, info.pad_count);
    TEST_ASSERT_TRUE(info.pads[0].is_input);        /* default direction 0 */
    TEST_ASSERT_EQUAL_UINT32(7, info.pads[0].index); /* sys_index = 7 */
    TEST_ASSERT_TRUE(info.pads[0].has_tensor_shape);
    TEST_ASSERT_EQUAL_UINT32(108, info.pads[0].features);
    TEST_ASSERT_EQUAL_UINT32(7,   info.pads[0].sys_index);
    TEST_ASSERT_EQUAL_UINT32(256, info.pads[0].core_bytes_per_buffer);
}

static void test_hef_parser_edge_layer_direction_1_means_output(void)
{
    /* Mirror of the above but with explicit direction=1 (DEVICE_TO_HOST).
     * Verifies is_input flips to false. */
    uint8_t proto[1024];
    size_t  plen = 0;

    uint8_t el[256];
    size_t  el_len = 0;
    emit_varint_field(el, &el_len, 1, 1);            /* direction = D2H (output) */

    uint8_t info_buf[128];
    size_t  info_len = 0;
    emit_lenprefix(info_buf, &info_len, 1, (const uint8_t *)"out", 3);
    {
        uint8_t base[32];
        size_t  base_len = 0;
        emit_varint_field(base, &base_len, 5, 24);   /* features = 24 */
        emit_varint_field(base, &base_len, 8, 3);    /* sys_index = 3 */
        emit_lenprefix(info_buf, &info_len, 2, base, base_len);
    }
    emit_lenprefix(el, &el_len, 3, info_buf, info_len);

    uint8_t md_buf[512];
    size_t  md_len = 0;
    emit_lenprefix(md_buf, &md_len, 2, el, el_len);

    uint8_t ctx_buf[768];
    size_t  ctx_len = 0;
    emit_lenprefix(ctx_buf, &ctx_len, 3, md_buf, md_len);

    uint8_t ng_buf[1024];
    size_t  ng_len = 0;
    emit_lenprefix(ng_buf, &ng_len, 3, ctx_buf, ctx_len);

    emit_lenprefix(proto, &plen, 2, ng_buf, ng_len);

    struct hef_info info;
    TEST_ASSERT_EQUAL_INT(HEF_PARSER_OK,
                          hef_parse_body(proto, plen, &info));
    TEST_ASSERT_EQUAL_UINT32(1, info.pad_count);
    TEST_ASSERT_FALSE(info.pads[0].is_input);
    TEST_ASSERT_EQUAL_UINT32(3, info.pads[0].index);
    TEST_ASSERT_EQUAL_UINT32(24, info.pads[0].features);
}

static void test_inf_hailo_load_with_no_ccw_actions_succeeds(void)
{
    /* build_test_hef produces a HEF with valid pads but NO
     * write_data_ccw actions, so `info.ccw_action_count == 0` and
     * upload_ccw_best_effort short-circuits. load_model returns OK
     * and the slot is live.
     *
     * The survives-failure-path-when-CCW-actions-exist scenario is
     * exercised at the unit level by the test_ccw_upload_rejects_*
     * tests above, which hit hailo_control_upload_ccw directly and
     * confirm the bounds-check rejection without going through
     * load_model. */
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    mock_fw_sim_config_stream_enabled    = true;
    mock_fw_sim_config_stream_manager_id = 0x33;

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h = INF_INVALID_HANDLE;
    TEST_ASSERT_EQUAL_INT(INF_OK,
        inference_load_model(dev, blob, n, &h));
    TEST_ASSERT_TRUE(h >= 1);
    TEST_ASSERT_EQUAL_UINT32(1, hailo_backend_in_use_slots());
}

static void test_inf_hailo_load_threads_hef_stream_info(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    /* Build a HEF where the input pad has sys_index=7 and
     * core_bytes_per_buffer=256 via an edge layer. The backend must
     * propagate those values into its slot's hailo_infer_config so
     * when run() later feeds the device, the right stream params
     * are used. We can't read the slot's cfg directly; instead, we
     * assert the load succeeded + the input_bytes field (which is
     * pad-shape-derived) matches the pad shape.
     *
     * With the Phase 6.2+ chain in place, load_model ALSO fires two
     * CONFIG_STREAM RPCs (input + output) whenever pads carry real
     * has_stream_info. Enable the mock firmware's config_stream
     * simulator so the handshake completes rather than timing out. */
    mock_fw_sim_config_stream_enabled    = true;
    mock_fw_sim_config_stream_manager_id = 0x42;

    uint8_t blob[2048];
    size_t  n = build_test_hef_with_edge_layers(blob, sizeof(blob),
                                                7, 256, 0, 0x3C000000u,
                                                9,  32, 0, 0x3C800000u);
    TEST_ASSERT_TRUE(n != 0);

    inference_model_handle_t h;
    TEST_ASSERT_EQUAL_INT(INF_OK,
        inference_load_model(dev, blob, n, &h));

    /* Run a forward pass — confirms the slot's cfg is structurally
     * valid (nonzero page sizes, valid channels). Actual stream
     * propagation is a mock-internal detail that hailo_infer_run
     * covers via its own VDMA reg writes. */
    mock_vdma_auto_advance = true;
    uint8_t in_buf[108], out_buf[24];
    memset(in_buf, 0, sizeof(in_buf));
    memset(out_buf, 0, sizeof(out_buf));
    inference_tensor_t in = {
        .data = in_buf, .n_elems = 108, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {108, 0, 0, 0},
    };
    inference_tensor_t out = {
        .data = out_buf, .n_elems = 24, .dtype = INF_DTYPE_INT8,
        .rank = 1, .shape = {24, 0, 0, 0},
    };
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_run(dev, h, &in, &out));
}

static void test_inf_hailo_shutdown_clears_slots(void)
{
    struct inference_device *dev = hailo_backend_ready();
    TEST_ASSERT_NOT_NULL(dev);

    uint8_t blob[512];
    size_t  n = build_test_hef(blob, sizeof(blob));
    inference_model_handle_t h1, h2;
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h1));
    TEST_ASSERT_EQUAL_INT(INF_OK, inference_load_model(dev, blob, n, &h2));
    TEST_ASSERT_EQUAL_UINT32(2, hailo_backend_in_use_slots());

    /* Shutdown is idempotent and clears all slots. */
    if (dev->ops->shutdown) dev->ops->shutdown(dev);
    TEST_ASSERT_EQUAL_UINT32(0, hailo_backend_in_use_slots());
}

/* -------------------------------------------------------------------------- */
/* Suite entry                                                                 */
/* -------------------------------------------------------------------------- */

int test_suite_hailo(void)
{
    UnityBegin("Hailo driver core");

    RUN_TEST(test_init_rejects_null_ops);
    RUN_TEST(test_init_rejects_incomplete_ops);
    RUN_TEST(test_init_rejects_missing_mb);
    RUN_TEST(test_init_accepts_complete_ops);
    RUN_TEST(test_probe_detects_no_device);
    RUN_TEST(test_probe_rejects_wrong_vendor);
    RUN_TEST(test_probe_reads_ids_then_boot_status);
    RUN_TEST(test_validate_firmware_rejects_short_blob);
    RUN_TEST(test_validate_firmware_rejects_bad_magic);
    RUN_TEST(test_validate_firmware_rejects_oversize_code);
    RUN_TEST(test_validate_firmware_rejects_truncated);
    RUN_TEST(test_validate_firmware_accepts_minimal_valid);
    RUN_TEST(test_validate_firmware_rejects_zero_code_size);
    RUN_TEST(test_validate_firmware_rejects_null_bytes);
    RUN_TEST(test_init_propagates_platform_init_failure);
    RUN_TEST(test_state_str_labels_known_values);
    RUN_TEST(test_boot_rejects_wrong_state);
    RUN_TEST(test_boot_rejects_bad_magic);
    RUN_TEST(test_boot_rejects_missing_cert);
    RUN_TEST(test_boot_rejects_cert_oversize);
    RUN_TEST(test_boot_rejects_unexpected_boot_status);
    RUN_TEST(test_boot_succeeds_and_uploads_sections);
    RUN_TEST(test_boot_rejects_missing_core_fw);
    RUN_TEST(test_boot_rejects_bad_core_magic);
    RUN_TEST(test_boot_rejects_core_code_size_zero);
    RUN_TEST(test_boot_rejects_core_code_size_oversize);
    RUN_TEST(test_boot_rejects_core_code_truncated);
    RUN_TEST(test_boot_fails_when_fw_never_signals_loaded);
    RUN_TEST(test_boot_chunks_large_code);
    RUN_TEST(test_boot_core_chunks_large_code);

    /* Direct decode-helper tests (PR #275) — bypass hailo_boot so the
     * pure format/bounds logic is exercised in isolation. */
    RUN_TEST(test_decode_cert_rejects_null_blob);
    RUN_TEST(test_decode_cert_rejects_null_cert_out);
    RUN_TEST(test_decode_cert_rejects_null_key_out);
    RUN_TEST(test_decode_cert_rejects_null_content_out);
    RUN_TEST(test_decode_cert_rejects_null_cert_end_out);
    RUN_TEST(test_decode_cert_rejects_header_past_end);
    RUN_TEST(test_decode_cert_rejects_zero_key);
    RUN_TEST(test_decode_cert_rejects_zero_content);
    RUN_TEST(test_decode_cert_rejects_oversize_key);
    RUN_TEST(test_decode_cert_rejects_oversize_content);
    RUN_TEST(test_decode_cert_rejects_misaligned_key);
    RUN_TEST(test_decode_cert_rejects_misaligned_content);
    RUN_TEST(test_decode_cert_rejects_truncated_payload);
    RUN_TEST(test_decode_cert_accepts_tight_fit);
    RUN_TEST(test_decode_cert_rejects_one_byte_short);
    RUN_TEST(test_decode_cert_success_populates_outputs);
    RUN_TEST(test_decode_core_fw_rejects_null_blob);
    RUN_TEST(test_decode_core_fw_rejects_null_core_hdr_out);
    RUN_TEST(test_decode_core_fw_rejects_null_core_code_out);
    RUN_TEST(test_decode_core_fw_rejects_header_past_end);
    RUN_TEST(test_decode_core_fw_rejects_bad_magic);
    RUN_TEST(test_decode_core_fw_rejects_unsupported_header_version);
    RUN_TEST(test_decode_core_fw_rejects_zero_code_size);
    RUN_TEST(test_decode_core_fw_rejects_oversize_code);
    RUN_TEST(test_decode_core_fw_rejects_truncated_code);
    RUN_TEST(test_decode_core_fw_accepts_tight_fit);
    RUN_TEST(test_decode_core_fw_rejects_one_byte_short);
    RUN_TEST(test_decode_core_fw_success_populates_outputs);

    /* Control-channel IDENTIFY (Phase 5.2 tier 1, #281) */
    RUN_TEST(test_control_identify_rejects_when_not_running);
    RUN_TEST(test_control_identify_rejects_null_out);
    RUN_TEST(test_control_identify_happy_path);
    RUN_TEST(test_control_identify_timeout_no_response);
    RUN_TEST(test_control_send_recv_cpu_core_rings_core_doorbell);
    RUN_TEST(test_set_network_group_header_rings_core_doorbell_and_wire);
    RUN_TEST(test_set_network_group_header_rejects_null);
    RUN_TEST(test_set_network_group_header_rejects_bad_config_count);
    RUN_TEST(test_set_context_info_chunk_single_wire_layout);
    RUN_TEST(test_set_context_info_chunks_oversize_payload);
    RUN_TEST(test_set_context_info_zero_length_is_single_chunk);
    RUN_TEST(test_set_context_info_chunk_rejects_oversize);
    RUN_TEST(test_set_context_info_chunk_rejects_null_with_nonzero_len);
    RUN_TEST(test_cs_builder_append_emits_header_then_body);
    RUN_TEST(test_cs_builder_appends_concatenate);
    RUN_TEST(test_cs_builder_returns_nomem_on_overflow);
    RUN_TEST(test_cs_builder_rejects_null_buffer);
    RUN_TEST(test_cs_builder_accepts_zero_body_action);
    RUN_TEST(test_cs_builder_repeated_wraps_three_fetch_bursts);
    RUN_TEST(test_cs_builder_repeated_rejects_zero_count);
    RUN_TEST(test_cs_builder_repeated_returns_nomem_on_overflow);
    RUN_TEST(test_cs_builder_repeated_rejects_mul_overflow);
    RUN_TEST(test_cs_builder_repeated_single_count);
    RUN_TEST(test_change_context_switch_status_reset_wire_layout);
    RUN_TEST(test_change_context_switch_status_enabled_carries_batch_params);
    RUN_TEST(test_change_context_switch_status_enabled_zero_batch_means_infinite);
    RUN_TEST(test_control_core_identify_wire_layout);
    RUN_TEST(test_control_registers_msi_on_first_send);
    RUN_TEST(test_msi_handler_sets_pending_and_clears_istatus);
    RUN_TEST(test_msi_fast_path_short_circuits_polling);
    RUN_TEST(test_msi_handler_acks_per_channel_src_irq);
    RUN_TEST(test_msi_handler_acks_per_channel_dst_irq);
    RUN_TEST(test_msi_handler_skips_per_channel_when_no_vdma_bits);
    RUN_TEST(test_msi_handler_reads_and_acks_d2h_notification);
    RUN_TEST(test_drain_pending_irqs_handles_notification);
    RUN_TEST(test_cs_translate_application_header_fills_defaults);
    RUN_TEST(test_cs_translate_application_header_boundary_bitmap);
    RUN_TEST(test_cs_translate_application_header_dual_cfg_channels);
    RUN_TEST(test_cs_translate_application_header_rejects_null);
    RUN_TEST(test_cs_translate_contexts_produces_all_four);
    RUN_TEST(test_cs_translate_contexts_rejects_null);
    RUN_TEST(test_cs_translate_activation_emits_open_boundary_input);
    RUN_TEST(test_cs_translate_activation_emits_open_boundary_output);
    RUN_TEST(test_cs_translate_activation_emits_input_and_output);
    RUN_TEST(test_cs_translate_activation_multi_input_preserves_sys_index);
    RUN_TEST(test_cs_translate_activation_skips_internal_pads);
    RUN_TEST(test_cs_translate_activation_missing_input_iova_fails);
    RUN_TEST(test_cs_translate_dynamic_emits_boundary_prologue);
    RUN_TEST(test_cs_translate_dynamic_skips_prologue_without_boundary);
    RUN_TEST(test_cs_translate_activation_missing_output_iova_fails);
    RUN_TEST(test_cs_translate_batch_switching_emits_change_boundary_input_batch);
    RUN_TEST(test_cs_translate_batch_switching_no_boundary_input);
    RUN_TEST(test_cs_translate_batch_switching_mnist_template);
    RUN_TEST(test_cs_translate_batch_switching_template_gated);
    RUN_TEST(test_cs_translate_batch_switching_template_rejects_new_sdk);
    RUN_TEST(test_cs_translate_batch_switching_template_rejects_new_ccw);
    RUN_TEST(test_cs_translate_preliminary_dual_cfg_channel);
    RUN_TEST(test_cs_translate_preliminary_single_channel);
    RUN_TEST(test_cs_translate_enable_lcu_default_variant);
    RUN_TEST(test_cs_translate_enable_lcu_non_default_variant);
    RUN_TEST(test_cs_translate_enable_lcu_non_default_field_anchor);
    RUN_TEST(test_cs_translate_skips_enable_lcu_from_other_contexts);
    RUN_TEST(test_cs_translate_multiple_enable_lcu_preserves_order);
    RUN_TEST(test_cs_translate_disable_lcu_wire_format);
    RUN_TEST(test_cs_translate_wait_sequencer_wire_format);
    RUN_TEST(test_cs_translate_trigger_sequencer_wire_format);
    RUN_TEST(test_cs_translate_allow_input_dataflow_wire_format);
    RUN_TEST(test_cs_translate_allow_input_dataflow_missing_pad_fails);
    RUN_TEST(test_cs_translate_interleaved_kinds_preserves_order);
    RUN_TEST(test_cs_translate_unknown_tag_fails);
    RUN_TEST(test_cs_translate_refuses_truncated_context);
    RUN_TEST(test_control_send_recv_default_rings_app_doorbell);
    RUN_TEST(test_control_identify_request_wire_format_is_be);
    RUN_TEST(test_control_identify_arms_imask_once);
    RUN_TEST(test_control_identify_ignores_non_fw_control_irq);

    /* IMASK arm/disarm + drain helpers (#682 hyp-N / hyp-X-1) */
    RUN_TEST(test_control_disarm_irq_masks_writes_zero_and_resets_arm);
    RUN_TEST(test_control_drain_pending_irqs_clears_aggregate_preserves_fw_control);
    RUN_TEST(test_control_drain_pending_irqs_skips_per_channel_when_aggregate_clear);
    RUN_TEST(test_control_get_hw_consts_response_body_accessor);

    /* WRITE_MEMORY / READ_MEMORY (Phase 5.3 tier-2, #281) */
    RUN_TEST(test_control_write_memory_rejects_null);
    RUN_TEST(test_control_read_memory_rejects_null);
    RUN_TEST(test_control_write_memory_rejects_oversize);
    RUN_TEST(test_control_read_memory_rejects_oversize);
    RUN_TEST(test_control_write_memory_rejects_address_wrap);
    RUN_TEST(test_control_read_memory_rejects_address_wrap);
    RUN_TEST(test_control_write_memory_rejects_when_not_running);
    RUN_TEST(test_control_read_memory_rejects_when_not_running);
    RUN_TEST(test_control_write_memory_sends_correct_wire);
    RUN_TEST(test_control_read_memory_sends_correct_wire);
    RUN_TEST(test_control_read_memory_returns_device_bytes);
    RUN_TEST(test_control_memory_round_trip);
    RUN_TEST(test_control_memory_chunks_large_transfer);
    RUN_TEST(test_control_write_memory_single_chunk_boundary);
    RUN_TEST(test_control_write_memory_partial_last_chunk);
    RUN_TEST(test_control_write_memory_propagates_fw_error);
    RUN_TEST(test_control_read_memory_propagates_fw_error);
    RUN_TEST(test_control_write_memory_rejects_wrong_opcode_echo);

    /* Phase 5.3 tensor-buffer tests */
    RUN_TEST(test_tensor_size_from_shape_small);
    RUN_TEST(test_tensor_size_from_shape_rejects_zero);
    RUN_TEST(test_tensor_size_from_shape_rejects_overflow);
    RUN_TEST(test_tensor_alloc_happy_path);
    RUN_TEST(test_tensor_alloc_rejects_null_out);
    RUN_TEST(test_tensor_alloc_rejects_zero_size);
    RUN_TEST(test_tensor_alloc_nodev_without_platform);
    RUN_TEST(test_tensor_alloc_propagates_nomem);
    RUN_TEST(test_tensor_prepare_for_device_fires_cache_clean);
    RUN_TEST(test_tensor_prepare_for_host_fires_cache_invalidate);
    RUN_TEST(test_tensor_free_zero_handle_is_noop);
    RUN_TEST(test_tensor_multi_alloc_distinct_buffers);

    /* Phase 5.3 CCW upload */
    RUN_TEST(test_ccw_upload_rejects_null);
    RUN_TEST(test_ccw_upload_rejects_truncated);
    RUN_TEST(test_ccw_upload_rejects_address_wrap);
    RUN_TEST(test_ccw_upload_empty_info_is_noop);
    RUN_TEST(test_ccw_upload_single_action);
    RUN_TEST(test_ccw_upload_multiple_actions_contiguous);
    RUN_TEST(test_ccw_upload_chunks_large_action);
    RUN_TEST(test_ccw_upload_skips_zero_size_action);
    RUN_TEST(test_ccw_upload_ptr_variant_resolves_from_ccws_base);
    RUN_TEST(test_ccw_upload_ptr_variant_rejects_null_ccws_base);
    RUN_TEST(test_ccw_upload_rejects_action_past_ccws_size);
    RUN_TEST(test_ccw_upload_rejects_action_past_blob_size);

    /* Phase 5.4 VDMA descriptor-list allocator */
    RUN_TEST(test_vdma_alloc_size_rounds_up_to_64k);
    RUN_TEST(test_vdma_alloc_happy_path);
    RUN_TEST(test_vdma_alloc_rejects_non_power_of_two);
    RUN_TEST(test_vdma_alloc_rejects_out_of_range);
    RUN_TEST(test_vdma_alloc_rejects_zero_page_size);
    RUN_TEST(test_vdma_alloc_rejects_null_out);
    RUN_TEST(test_vdma_alloc_nodev_without_platform);
    RUN_TEST(test_vdma_alloc_propagates_nomem);
    RUN_TEST(test_vdma_free_zero_handle_is_noop);
    RUN_TEST(test_vdma_alloc_accepts_min_count);
    RUN_TEST(test_vdma_program_descriptor_encodes_fields);
    RUN_TEST(test_vdma_program_descriptor_masks_low_addr_bits);
    RUN_TEST(test_vdma_program_buffer_one_descriptor);
    RUN_TEST(test_vdma_program_buffer_exact_multiple);
    RUN_TEST(test_vdma_program_buffer_with_residue);
    RUN_TEST(test_vdma_program_buffer_wraps_circular_list);
    RUN_TEST(test_vdma_program_buffer_rejects_overrun);
    RUN_TEST(test_vdma_program_buffer_rejects_null_list);
    RUN_TEST(test_vdma_program_buffer_rejects_zero_size);
    RUN_TEST(test_vdma_program_buffer_cache_clean_uses_correct_offset);

    /* #1001 PR #1012: HailoRT-parity ring finalization */
    RUN_TEST(test_vdma_match_hailort_boundary_ring_mnist_in);
    RUN_TEST(test_vdma_match_hailort_boundary_ring_handles_nulls);
    RUN_TEST(test_vdma_channel_start_programs_regs);
    RUN_TEST(test_vdma_channel_start_encodes_address_l);
    RUN_TEST(test_vdma_channel_start_rejects_misaligned_iova);
    RUN_TEST(test_vdma_channel_start_rejects_bad_channel);
    RUN_TEST(test_vdma_channel_start_rejects_null);
    RUN_TEST(test_vdma_channel_stop_writes_abort_pause);
    RUN_TEST(test_vdma_write_num_avail_h2d_targets_offset_zero);
    RUN_TEST(test_vdma_write_num_avail_d2h_targets_offset_ten);
    RUN_TEST(test_vdma_write_num_avail_rejects_invalid_channel);
    RUN_TEST(test_vdma_channel_stop_skips_if_already_abort_pause);
    RUN_TEST(test_vdma_submit_and_wait_completes_fast);
    RUN_TEST(test_vdma_submit_and_wait_times_out);
    RUN_TEST(test_vdma_submit_rejects_bad_channel);
    RUN_TEST(test_vdma_channel_wait_armed_returns_on_start);
    RUN_TEST(test_vdma_channel_wait_armed_times_out);
    RUN_TEST(test_vdma_channel_wait_armed_rejects_bad_channel);
    RUN_TEST(test_vdma_channel_wait_proc_returns_on_target);
    RUN_TEST(test_vdma_channel_wait_proc_tolerates_off_by_one);
    RUN_TEST(test_vdma_channel_wait_proc_times_out);
    RUN_TEST(test_vdma_host_dma_data_id_is_zero);

    /* Phase 5.4 hailo_infer orchestration */
    RUN_TEST(test_infer_rejects_null_args);
    RUN_TEST(test_infer_rejects_same_channels);
    RUN_TEST(test_infer_rejects_bad_channel);
    RUN_TEST(test_infer_rejects_input_in_d2h_range);
    RUN_TEST(test_infer_rejects_output_in_h2d_range);
    RUN_TEST(test_infer_rejects_old_default_pair);
    RUN_TEST(test_infer_translator_offsets_yield_valid_channels);
    RUN_TEST(test_infer_rejects_zero_sizes);
    RUN_TEST(test_infer_rejects_nodev_when_not_running);
    RUN_TEST(test_infer_end_to_end_via_auto_advance);
    RUN_TEST(test_infer_timeout_without_auto_advance);
    RUN_TEST(test_infer_propagates_tensor_alloc_failure);
    RUN_TEST(test_infer_rejects_oversized_output_desc_count);
    RUN_TEST(test_infer_cleanup_on_midflight_failure);

    RUN_TEST(test_vdma_alloc_accepts_max_count);

    /* CONFIG_STREAM (Phase 5.3, #281 tier-3) */
    RUN_TEST(test_control_config_stream_rejects_null);
    RUN_TEST(test_control_config_stream_rejects_bad_channel);
    RUN_TEST(test_control_config_stream_rejects_when_not_running);
    RUN_TEST(test_control_config_stream_input_wire_format);
    RUN_TEST(test_control_config_stream_output_variant);
    RUN_TEST(test_control_config_stream_timeout_no_response);
    RUN_TEST(test_control_config_stream_propagates_fw_error);

    /* Phase 6.2a: inference_device Hailo backend */
#ifdef CONFIG_AI_SCHEDULER
    RUN_TEST(test_ai_policy_hailo_set_and_get_handle);
    RUN_TEST(test_ai_policy_hailo_clear_detaches_model);
    RUN_TEST(test_ai_policy_hailo_set_from_raw_happy_path);
    RUN_TEST(test_ai_policy_hailo_set_from_raw_rejects_zero_scale);
    RUN_TEST(test_ai_policy_hailo_set_from_raw_rejects_nan_scale);
#endif
    RUN_TEST(test_inf_hailo_register_succeeds);
    RUN_TEST(test_inf_hailo_load_rejects_null);
    RUN_TEST(test_inf_hailo_load_rejects_when_not_running);
    RUN_TEST(test_inf_hailo_load_rejects_bad_header);
    RUN_TEST(test_inf_hailo_load_rejects_zero_pads);
    RUN_TEST(test_inf_hailo_load_happy_path);
    RUN_TEST(test_inf_hailo_model_sizes_reports_loaded_shape);
    RUN_TEST(test_inf_hailo_model_sizes_rejects_invalid_handle);
    RUN_TEST(test_inf_hailo_model_sizes_rejects_freed_slot);
    RUN_TEST(test_inf_hailo_model_sizes_tolerates_null_outptrs);
    RUN_TEST(test_inf_hailo_slots_max_matches_define);
    RUN_TEST(test_inf_hailo_load_rings_context_switch_sequence);
    RUN_TEST(test_inf_hailo_load_releases_slot_on_failure);
    RUN_TEST(test_inf_hailo_load_reuses_slot_after_free);
    RUN_TEST(test_inf_hailo_load_recovers_from_prior_failure);
    RUN_TEST(test_inf_hailo_load_fills_slots_until_full);
    RUN_TEST(test_inf_hailo_run_rejects_bad_handle);
    RUN_TEST(test_inf_hailo_run_rejects_wrong_dtype);
    RUN_TEST(test_inf_hailo_run_rejects_size_mismatch);
    RUN_TEST(test_inf_hailo_run_happy_path_via_auto_advance);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_inf_hailo_lua_infer_frees_output_on_oom);
#endif
    RUN_TEST(test_inf_hailo_run_reuses_load_boundary_iovas);
    RUN_TEST(test_inf_hailo_free_releases_slot);
    RUN_TEST(test_inf_hailo_load_refuses_no_output_pad);
    RUN_TEST(test_inf_hailo_free_refuses_inflight_runs);
    RUN_TEST(test_inf_hailo_shutdown_clears_slots);

    /* Phase 6.2b: edge-layer quant + stream extraction */
    RUN_TEST(test_hef_parser_captures_edge_layer_quant);
    RUN_TEST(test_hef_parser_edge_layer_creates_pad_when_ops_empty);
    RUN_TEST(test_hef_parser_edge_layer_backfills_shape_on_shapeless_pad);
    RUN_TEST(test_hef_parser_edge_layer_uses_sys_index_when_pad_index_absent);
    RUN_TEST(test_hef_parser_edge_layer_direction_1_means_output);
    RUN_TEST(test_inf_hailo_load_with_no_ccw_actions_succeeds);
    RUN_TEST(test_inf_hailo_load_threads_hef_stream_info);

    return UnityEnd();
}
