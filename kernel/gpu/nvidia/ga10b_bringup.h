/*
 * ga10b_bringup.h — GA10B (Jetson integrated Ampere) nvgpu-native bringup.
 *
 * Sibling to bringup.h, which covers discrete Ampere (GSP-RM, SEC2 Booter,
 * WPR2). GA10B ships different firmware and uses a different boot model:
 *
 *   1. ACR-GSP on GSP Falcon — the root of trust; loads + verifies the
 *      LS (Low-Security) ucodes into WPR and hands control to each.
 *   2. FECS (GR front-end) — context-switch ucode on GR Falcon.
 *   3. GPCCS (per-GPC front-end) — context-switch ucode on GPC Falcon.
 *   4. PMU — power / thermal management on PMU Falcon.
 *   5. Address-space / inst-block setup — minimal GMMU config.
 *   6. Channel creation — runlist + pushbuffer ring.
 *   7. First method submission — NOP + SEMAPHORE_RELEASE smoke test.
 *
 * All 11 functions of `struct gsp_platform_ops` (gsp.h) still apply —
 * we reuse the vtable dispatch layer, the Falcon driver (falcon.c),
 * and the gpu_platform MMIO helpers unchanged. The phases themselves
 * are net-new.
 *
 * See docs/archive/investigations/jetson-nvgpu-bringup-research.md for the architectural
 * motivation and per-phase details.
 */

#ifndef GPU_NVIDIA_GA10B_BRINGUP_H
#define GPU_NVIDIA_GA10B_BRINGUP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ga10b_channel_handoff.h"     /* struct ga10b_pipeline_op_v7 */

#include "falcon.h"

enum ga10b_bringup_state {
    GA10B_BRINGUP_INIT,
    GA10B_BRINGUP_ACR_RUNNING,
    GA10B_BRINGUP_FECS_UP,
    GA10B_BRINGUP_GPCCS_UP,
    GA10B_BRINGUP_PMU_UP,
    GA10B_BRINGUP_ENGINES_READY,
    GA10B_BRINGUP_CHANNEL_OPEN,
    GA10B_BRINGUP_METHOD_ACCEPTED,
    GA10B_BRINGUP_FAILED,
};

/*
 * GA10B firmware blob identifiers. Mirrors enum gsp_firmware_kind in
 * gsp.h but uses a distinct enum because the ucode set is entirely
 * different (no GSP-RM, no Booter Load, no bootloader).
 */
enum ga10b_firmware_kind {
    GA10B_FW_ACR_TEXT = 0,
    GA10B_FW_ACR_DATA,
    GA10B_FW_ACR_MANIFEST,
    GA10B_FW_FECS,              /* ucode descriptor; actual code inside ACR */
    GA10B_FW_FECS_SIG,          /* PKC signature for FECS */
    GA10B_FW_GPCCS,
    GA10B_FW_GPCCS_SIG,
    GA10B_FW_PMU_IMAGE,
    GA10B_FW_PMU_DESC,          /* v4 descriptor — IMEM/DMEM layout */
    GA10B_FW_PMU_SIG,
    GA10B_FW_NET_A,             /* cold-boot NET image (default pick) */
    GA10B_FW_NET_B,
    GA10B_FW_NET_C,
    GA10B_FW_NET_D,
    GA10B_FW_SAFETY_TEXT,       /* safety scheduler — optional */
    GA10B_FW_SAFETY_DATA,
    GA10B_FW_SAFETY_MANIFEST,
    GA10B_FW_KIND_COUNT,
};

struct ga10b_firmware_blob {
    const uint8_t *data;
    size_t         size;
};

/*
 * Fetch a firmware blob. Returns 0 on success, -1 if the build was not
 * configured with -DGA10B_FIRMWARE_DIR=... (no firmware embedded).
 *
 * The memory backing `*out` is read-only rodata in the kernel image;
 * callers must not free it. Lifetime is the kernel's.
 */
int ga10b_firmware_get(enum ga10b_firmware_kind kind,
                       struct ga10b_firmware_blob *out);

/*
 * Top-level state carried across phases. Allocate on the caller's
 * stack (it's ~200 bytes) or as a static. Passed to every phase
 * function so all diagnostic state is discoverable from outside.
 */
struct ga10b_bringup {
    struct falcon gsp_flcn;     /* GSP Falcon — runs ACR, then idle */
    struct falcon fecs_flcn;    /* GR front-end Falcon */
    struct falcon gpccs_flcn;   /* GPC Falcon (first GPC only for GA10B) */
    struct falcon pmu_flcn;     /* PMU Falcon */

    enum ga10b_bringup_state state;
    int last_error_phase;       /* -1 = no failure */

    /* WPR region carved out of FB/unified memory for ACR */
    uint64_t wpr_phys;          /* GPU-visible base */
    uint32_t wpr_size;          /* bytes */

    /* Instance block for the first channel (phase 6) */
    uint64_t inst_block_phys;
    uint32_t inst_block_size;
};

/* ---- Phase entry points ----
 *
 * Each function advances `b->state` on success. On failure, sets
 * b->last_error_phase and returns -1. The harness calls these in
 * order for an end-to-end bringup, or individually for debugging.
 */

int ga10b_bringup_prepare(struct ga10b_bringup *b);

/* Write back and evict the GPU L2's sysmem lines (FB_FLUSH +
 * L2_FLUSH_DIRTY + L2_SYSMEM_INVALIDATE + FB_FLUSH). Called between
 * dispatches by the post-launch coherency sites. Returns 0 on
 * success, -1 on UFLUSH timeout. */
int ga10b_l2_evict_sysmem(void);

/* Phase 1: ACR on GSP Falcon — establishes WPR, loads LS ucodes. */
int ga10b_bringup_acr(struct ga10b_bringup *b);

/* Phase 2: FECS boot — GR front-end context switch. */
int ga10b_bringup_fecs(struct ga10b_bringup *b);

/* Phase 3: GPCCS boot — GPC context switch. */
int ga10b_bringup_gpccs(struct ga10b_bringup *b);

/* Phase 4: PMU boot — power/thermal management. */
int ga10b_bringup_pmu(struct ga10b_bringup *b);

/* Phase 5: FECS method gateway — submit DISCOVER_IMAGE_SIZE via the
 * FECS push registers to verify the GR engine is alive.
 * No channel, GMMU, or page tables needed. Advances state to
 * ENGINES_READY on success. */
int ga10b_bringup_address_space(struct ga10b_bringup *b);

/* Returns the `pipeline_kind` of the handoff currently loaded into
 * the file-scope `g_handoff`. Callers use this to detect when a
 * different bringup instance has since overwritten g_handoff
 * (since g_handoff is shared, two bringup instances of different
 * kinds can't both be "live" — the most recent install wins).
 * Returns 0 (MNIST) if no handoff has been loaded yet (g_handoff is
 * zero-initialised, kind=0=MNIST). */
uint32_t ga10b_bringup_active_pipeline_kind(void);

/* Read-only view of the handoff currently in `g_handoff`. Returns
 * NULL if no handoff has been installed (the cold bring-up,
 * `nvgpu cold`, installs one). The pointer is stable for the kernel's
 * lifetime; the only writer is ga10b_bringup_install_handoff, which
 * copies a validated handoff block into `g_handoff`. */
const struct ga10b_channel_handoff *ga10b_bringup_handoff(void);

/* Long-lived bringup state shared by the `nvgpu` shell verbs in
 * shell_sys.c and the SLM-runtime FFI (`slm_runtime_dispatch_rmsnorm_simt`,
 * #714 §B.3), which reads it to fire dispatches through the cold
 * channel. Returns NULL on non-Jetson platforms (where the bringup
 * state doesn't exist).
 *
 * Caller responsibility: only dispatch once a channel is installed
 * (state >= 6); otherwise dispatches will fail because the channel
 * handoff fields haven't been populated. */
struct ga10b_bringup *ga10b_bringup_state(void);

/* Use a channel SLM-OS created itself (UEFI-direct cold bring-up,
 * #1088). Validates `h`, copies it as the active handoff and moves `b` to
 * CHANNEL_OPEN so the submit/launch paths run on it. */
int ga10b_bringup_install_handoff(struct ga10b_bringup *b,
                                  const struct ga10b_channel_handoff *h);

/* ga10b_bringup_install_handoff under the GPU dispatch lock, so a
 * dispatch on another CPU never sees a half-copied handoff or a reset
 * QMD-pool cursor. Use this from anything that can run after boot (the
 * cold bring-up steps are re-runnable from the shell). Defined in
 * kernel/src/slm_ffi.c, which owns the lock. */
int slm_gpu_install_handoff(struct ga10b_bringup *b,
                            const struct ga10b_channel_handoff *h);

/* Run `fn(arg)` under the GPU dispatch lock (IRQs masked) and return
 * its result. For work that must not interleave with a dispatch on another
 * CPU: GPU address-space updates (page-table writes, TLB invalidates) and the
 * shell verbs that use the channel. IRQs stay masked throughout, so `fn` must not
 * allocate or take the lock, and shouldn't print on any repeated path.
 * Defined in kernel/src/slm_ffi.c. */
int slm_gpu_call_locked(int (*fn)(void *), void *arg);

/* True when a handoff has been installed with
 * ga10b_bringup_install_handoff (a channel SLM-OS built), false when
 * none has. Lets slm_ffi.c's ensure_bringup use the installed channel
 * instead of running the cold bring-up again. */
bool ga10b_bringup_handoff_is_local(void);

/* The active handoff's QMD-pool cursor (next slot to author). Install
 * resets it to 0; the cold channel's per-kind switch saves it for the
 * outgoing kind and restores the incoming kind's, so a kind keeps
 * rotating through its own pool across switches (#558, #1092). Call
 * with the GPU dispatch lock held. */
uint32_t ga10b_bringup_qmd_pool_cursor(void);
void ga10b_bringup_qmd_pool_cursor_set(uint32_t next_slot);

/* Per-op dispatch tracing toggle. Default OFF. When ON, every
 * `ga10b_submit_and_poll` call and every pipeline op emits ~7
 * lines of qmd / GPFIFO / doorbell / poll / payload state — useful
 * for debugging a wedged dispatch but ~64 lines per inference,
 * which drowns the console at steady state. Exposed via the
 * `gpu debug [on|off|status]` shell command. Errors and pipeline-
 * level summary lines bypass this gate and always print. */
void ga10b_dispatch_verbose_set(bool on);

bool ga10b_dispatch_verbose_get(void);

/* Per-op wall time (ns) of the last completed v5/v6 pipeline dispatch
 * of any kind, submit through that op's drain-waiting semaphore
 * release (#1036). Copies up to `max` entries into `out` and returns
 * how many; `*n_total` (if non-NULL) gets the dispatch's full op count,
 * which can exceed `max`. Both are 0 if none yet, or the last dispatch
 * failed. Diagnostic, unsynchronised. */
uint32_t ga10b_bringup_last_pipeline_op_ns(uint64_t *out, uint32_t max,
                                           uint32_t *n_total);

/* #788 diagnostic: latch FECS_CURRENT_CTX + fb_mmu_fault_inst +
 * fb_mmu_fault_addr + fb_mmu_fault_info in one tight read window,
 * decode the inst-block physical addresses, hex-dump both inst
 * blocks' 4 KB contents, and scan for pointer-encoded forms of the
 * canonical fault VA `0xc01000`.
 *
 * The atomic latch prevents a fresh MMU fault landing during the
 * slow per-byte DRAM dump from clobbering the registers we wanted
 * to capture — a problem hit when probing via the `peek` shell
 * command over serial (see `issue_788_path_b_diagnostic.md` in
 * the project memory).
 *
 * `tag` is the log prefix for the latch line; per-inst-block dumps
 * tag themselves "GA10B-INST-CTX" and "GA10B-INST-FAULT" so the
 * captured UART log can grep them apart regardless of the caller's
 * outer tag.
 *
 * Hooked into `ga10b_dump_gr_state` so every wedge handler that
 * prints the GR-state register snapshot also dumps the inst blocks.
 */
void ga10b_dump_inst_blocks_atomic(const char *tag);

/* True when [phys, phys + bytes) lies in Jetson DRAM that the VMM maps
 * (0x80000000..0x240000000, minus the OP-TEE carveout), so the caller
 * may dereference it. Moved from the removed ga10b_gmmu.c (#1252). */
bool ga10b_phys_in_dram(uint64_t phys, size_t bytes);

/* Phase 7: Submit host-family SEMAPHORE_RELEASE as smoke test.
 * Returns 0 iff the semaphore is observed at its target VA within
 * timeout. PBDMA-decoded; bypasses GR. */
int ga10b_bringup_smoke_test(struct ga10b_bringup *b);

/* Phase 7 (compute variant): submit AMPERE_COMPUTE_B-class
 * SEMAPHORE_RELEASE. Same success criterion. Validates that the GR
 * engine's compute pipeline accepts method dispatch on the installed
 * channel — a prerequisite for future QMD-based compute kernel
 * dispatch. Unblocked by PR #295 (method-header encoding fix); the
 * earlier MME_FE1 blocker (#291) was a symptom of the broken
 * encoding, not a missing MME init. */
int ga10b_bringup_smoke_test_compute(struct ga10b_bringup *b);

/* Size of the Phase 7 SEMAPHORE_RELEASE pushbuffer in dwords. */
#define GA10B_SEMA_RELEASE_PB_DWORDS  10u

/* Phase 7 pushbuffer builder (pure logic — no MMIO, no globals).
 *
 * Writes GA10B_SEMA_RELEASE_PB_DWORDS dwords to `pb`, encoding a host
 * SEMAPHORE_RELEASE that will cause the GPU to write `payload` (32-bit)
 * to `sem_gpu_va` after completing all prior work (RELEASE_WFI_EN).
 *
 * The encoding uses the Volta+ new-style host-semaphore methods at
 * byte offsets 0x5C–0x6C (legacy SEMAPHOREA/B/C/D at 0x10–0x1C aren't
 * routed on AMPERE_CHANNEL_GPFIFO_A on GA10B). Method headers carry
 * `method_id = byte_off / 4` at bits [12:0] (NVC56F_METHOD_HEADER_INC
 * macro in ga10b_bringup.c). A prior iteration placed byte_off at
 * [11:0] instead — PBDMA advanced GP_GET on the malformed header but
 * silently discarded the method, so the sema never fired. Validated
 * live on jetson-nano-2 (2026-04-18) against nvgpu's own gv11b sema
 * cmdbuf literal encoding.
 *
 * **Buffer contract:** `pb` must point to at least
 * GA10B_SEMA_RELEASE_PB_DWORDS uint32_t slots. Returns the dword
 * count written (always GA10B_SEMA_RELEASE_PB_DWORDS). Exposed in the
 * public header so host tests can verify the encoding without running
 * on hardware. */
uint32_t ga10b_build_sema_release_pushbuffer(uint32_t *pb,
                                             uint64_t sem_gpu_va,
                                             uint32_t payload);

/* Size of the COMPUTE_B SEMAPHORE_RELEASE pushbuffer in dwords.
 *
 * Layout: SET_OBJECT header+data + 5 semaphore method header+data
 * pairs = 12 dwords. */
#define GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS  12u

/* AMPERE_COMPUTE_B class ID — what SET_OBJECT binds to a subchannel
 * in the compute-class pushbuffer path. Authoritative per NVIDIA
 * clc7c0.h and nvgpu's gr_compute_class_v() in hw_gr_ga10b.h.
 * Exposed in the header so host tests assert against the symbolic
 * name rather than a bare literal. */
#define GA10B_AMPERE_COMPUTE_B_CLASS_ID  0xC7C0u

/* Flags for `ga10b_build_compute_sema_release_pushbuffer`. */
#define GA10B_SEMA_FLUSH_DISABLE   (1u << 0)  /* bit 5 of NVC7C0_REPORT_-
                                                * SEMAPHORE_EXECUTE — fire
                                                * immediately when the host
                                                * engine processes the
                                                * method, do NOT wait for
                                                * GR pipeline drain. */

/* Phase 7 pushbuffer builder — compute-class variant (pure logic).
 *
 * Writes GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS dwords to `pb`,
 * encoding:
 *
 *   1. SET_OBJECT (method 0) binding AMPERE_COMPUTE_B (class 0xC7C0)
 *      to subchannel 1. NVK's nv_push.h pins compute classes
 *      (0x90C0..0xC7C0) to subch 1 and graphics classes
 *      (0x9097..0xC797) to subch 0; nvgpu enforces this via
 *      validate_class_veid_pbdma and rejects the (COMPUTE_B, subch 0,
 *      veid>=1) tuple as CLASS_SUBCH_MISMATCH. This was the root
 *      cause of #273.
 *   2. AMPERE_COMPUTE_B's own REPORT_SEMAPHORE_* methods at byte
 *      offsets 0x158..0x168 (from clc7c0.h), all on subch 1. These
 *      differ from the host-channel semaphore family at 0x5C..0x6C
 *      both in byte offset and in the EXECUTE encoding — COMPUTE_B
 *      uses OPERATION_RELEASE=0 (not 1), plus STRUCTURE_SIZE bits
 *      [4:3] that must be SEMAPHORE_ONE_WORD (1<<3) for a 32-bit
 *      payload.
 *
 * `flags` controls optional EXECUTE bits. `0` = FLUSH_DISABLE=0, which
 * was taken to mean "wait for compute drain then release"; on GA10B it
 * does not wait for launched grids (#1145): completion of launched work
 * needs ga10b_build_compute_drain_sema_release_pushbuffer.
 * `GA10B_SEMA_FLUSH_DISABLE` flips bit 5 of EXECUTE so the host
 * engine fires the release as soon as it processes the method —
 * used by the pre-launch diagnostic sema in
 * `ga10b_dispatch_v7_pipeline_inline` (#838) to discriminate "host
 * engine never reached the sema entries" (poll == 0) from "host
 * engine fired pre-sema but GR never drained" (poll ==
 * GA10B_SEMA_PRELAUNCH_PAYLOAD).
 *
 * **Buffer contract:** `pb` must point to at least
 * GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS uint32_t slots. Returns the
 * dword count (always GA10B_COMPUTE_SEMA_RELEASE_PB_DWORDS). */
uint32_t ga10b_build_compute_sema_release_pushbuffer(uint32_t *pb,
                                                     uint64_t sem_gpu_va,
                                                     uint32_t payload,
                                                     uint32_t flags);

/* Size of the drained COMPUTE_B semaphore release in dwords: SET_OBJECT
 * pair, WAIT_FOR_IDLE, INVALIDATE_SHADER_CACHES {DATA, FLUSH_DATA}, then
 * the five REPORT_SEMAPHORE pairs = 14 dwords. */
#define GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS  14u

/* INVALIDATE_SHADER_CACHES value the drain uses: DATA (bit 4) |
 * FLUSH_DATA (bit 2), as ga10b_prog.c's emit_drain. */
#define GA10B_SHADER_CACHES_DATA_FLUSH  0x0014u

/* The completion signal for launched work (#1145, #1338, #1292).
 *
 * Writes GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS dwords to `pb`:
 *
 *   1. SET_OBJECT binding AMPERE_COMPUTE_B to subchannel 1;
 *   2. WAIT_FOR_IDLE (method 0x0110): the front end stalls until every
 *      launched grid has finished;
 *   3. INVALIDATE_SHADER_CACHES with DATA | FLUSH_DATA: the SM data
 *      caches write their dirty lines back to L2;
 *   4. the REPORT_SEMAPHORE release of
 *      ga10b_build_compute_sema_release_pushbuffer(flags 0).
 *
 * A REPORT_SEMAPHORE release with FLUSH_DISABLE=0 alone does NOT wait for
 * launched grids on GA10B. Measured on jetson-nano-2 (UEFI-direct): with
 * only the release after an operator-library launch, NV_PGRAPH_STATUS
 * (0x400700) read the moment the semaphore matched was 0x01242001 (busy)
 * on 140 of 140 dispatches, and 23 of 80 RMSNorm dispatches following a
 * GPU program returned the output buffer's prefill, which read correct
 * 20 us later. With WAIT_FOR_IDLE and the flush in front, the status read
 * 0 on 140 of 140 and 0 of 80 returned stale data. ga10b_prog.c's
 * emit_drain records the same behaviour for the GPU program.
 *
 * **Buffer contract:** `pb` must hold at least
 * GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS uint32_t slots. Returns the
 * dword count (always GA10B_COMPUTE_DRAIN_SEMA_RELEASE_PB_DWORDS). */
uint32_t ga10b_build_compute_drain_sema_release_pushbuffer(uint32_t *pb,
                                                           uint64_t sem_gpu_va,
                                                           uint32_t payload);

/* Submit a prebuilt pushbuffer through the installed channel and poll
 * the semaphore at `poll_phys` for `expected_payload`. Drives the
 * full GPFIFO + USERD + doorbell sequence and polls the semaphore
 * for up to 2 seconds.
 *
 *   `b`                 - bringup state (must be advanced past PMU_UP /
 *                         ENGINES_READY, i.e. a channel installed)
 *   `pb_buf, pb_dwords` - the prebuilt pushbuffer
 *   `poll_phys`         - identity-mapped phys of a u32 the GPU will
 *                         write `expected_payload` to when the
 *                         pushbuffer's terminating semaphore release
 *                         fires
 *   `expected_payload`  - the value the caller's pushbuffer encoded
 *                         as the sema-release payload (typically
 *                         GA10B_SMOKETEST_SEM_PAYLOAD = 0xCAFE)
 *   `error_phase`       - returned on submit refusal so the caller's
 *                         phase-tracking can attribute the failure
 *   `tag`               - short string used in error / debug prints
 *
 * Returns 0 on success (semaphore fired with expected payload), the
 * `error_phase` value on submit-refused failures (e.g. pb_dwords
 * exceeds the channel's pushbuffer size), or a negative non-`error_phase`
 * value on dispatch timeout. Exposed in the public header so the CE
 * dispatcher in `ga10b_ce.c` can submit CE pushbuffers through the
 * same channel as the compute path. */
int ga10b_submit_and_poll(struct ga10b_bringup *b,
                          const uint32_t *pb_buf,
                          uint32_t pb_dwords,
                          uint64_t poll_phys,
                          uint32_t expected_payload,
                          int error_phase,
                          const char *tag);

/* Size of the compute-kernel-launch pushbuffer in dwords.
 *
 * Layout (14 dwords):
 *   [0]     INC header SET_OBJECT
 *   [1]     class_id (AMPERE_COMPUTE_B)
 *   [2]     INC header count=2 SET_SHADER_SHARED_MEMORY_WINDOW_A
 *   [3-4]   upper (0) / lower (0xfe000000) of shared-mem window base
 *   [5]     INC header count=2 SET_SHADER_LOCAL_MEMORY_WINDOW_A
 *   [6-7]   upper (0) / lower (0xff000000) of local-mem window base
 *   [8]     IMMD INVALIDATE_SKED_CACHES
 *   [9]     IMMD INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI
 *   [10]    IMMD INVALIDATE_SHADER_CACHES (all bits = 0x1017)
 *   [11]    INC header SEND_PCAS_A
 *   [12]    QMD address shifted right 8
 *   [13]    IMMD SEND_SIGNALING_PCAS2_B action=INVALIDATE_COPY_SCHEDULE */
#define GA10B_LAUNCH_KERNEL_PB_DWORDS 14u

/* Pure-logic builder for the compute-kernel-launch pushbuffer. QMD
 * must be 256-byte aligned so that qmd_gpu_va >> 8 fits the
 * SEND_PCAS_A_QMD_ADDRESS_SHIFTED8 field.
 *
 * **Ampere vs Turing split:** Mesa's NVK uses SEND_SIGNALING_PCAS_B
 * for `cls_compute <= TURING_COMPUTE_A` and SEND_SIGNALING_PCAS2_B
 * for newer (Ampere+). GA10B is Ampere, so this builder always emits
 * PCAS2_B with PCAS_ACTION = INVALIDATE_COPY_SCHEDULE (0xA). Using
 * the Turing-era PCAS_B on Ampere silently no-ops the dispatch
 * while still advancing GP_GET — observed empirically on
 * jetson-nano-1 (2026-04-21) before the fix; documented here so a
 * future cross-arch refactor doesn't regress.
 *
 * Buffer contract: `pb` must point to at least
 * GA10B_LAUNCH_KERNEL_PB_DWORDS uint32_t slots. */
uint32_t ga10b_build_launch_kernel_pushbuffer(uint32_t *pb,
                                              uint64_t qmd_gpu_va);

/* Queue one prebuilt GPFIFO entry and ring the doorbell, without waiting.
 * Caller holds g_gpu_dispatch_lock. 0, or -1 without a usable handoff. */
int ga10b_bringup_submit_gp_entry(uint64_t entry);
/* GR, FECS, MMU fault and PBDMA state to the console. */
void ga10b_bringup_dump_fault_state(const char *tag);

/* Channel recovery (#1171). The active handoff's GPFIFO cursor back to 0,
 * after ga10b_chan_reset put RAMFC and USERD there. Every stored
 * pipeline kind takes its cursor from the active handoff when it is
 * switched in, so this covers them all. Caller excludes dispatchers. */
void ga10b_bringup_reset_gpfifo_cursor(void);

/* Probe the active channel after a recovery: a host semaphore release
 * (PBDMA alive) and a compute one after a GR drain (the engine loads the
 * context and runs methods), each waited for up to `timeout_us`. 0 when
 * both land. On failure *failed says which: 1 host, 2 compute, 3 no
 * handoff. Prints nothing. Caller excludes dispatchers. */
int ga10b_bringup_probe_channel(uint32_t timeout_us, uint32_t *failed);
#define GA10B_PROBE_SEMA_HOST_OFFSET   0xA00u   /* clear of GA10B_SEMA_PAGE_OFFSET */
#define GA10B_PROBE_SEMA_GR_OFFSET     0xA40u
#define GA10B_PROBE_PAYLOAD_HOST       0x1171A001u
#define GA10B_PROBE_PAYLOAD_GR         0x1171A002u

/* Size of the launch-kernel-with-semaphore pushbuffer in dwords.
 *
 * Extends GA10B_LAUNCH_KERNEL_PB_DWORDS (14) with a REPORT_SEMAPHORE
 * release tail (10 dwords: payload lower/upper, address lower/upper,
 * execute, each as a 1-method-1-data pair). Total: 24 dwords.
 *
 * The semaphore release on AMPERE_COMPUTE_B with default flags waits
 * for prior compute to drain and flushes L2 → DRAM before the release
 * write becomes visible. Reference: NVK's
 * `nvk_cmd_dispatch.c::nvk_dispatch_signal_semaphore` on Volta+
 * uses the same NVC7C0_REPORT_SEMAPHORE_EXECUTE encoding for kernel
 * completion (mesa-nvk_cmd_dispatch.c around the `OPERATION_RELEASE`
 * branch); the `STRUCTURE_SIZE_ONE_WORD` + default `FLUSH_DISABLE=0`
 * combination is what triggers the L2 flush.
 *
 * Using this instead of a value-sentinel poll on the kernel's output
 * buffer guarantees:
 *   - completion signal is independent of the kernel's output values
 *     (fixes the polling-zero deadlock for inputs whose sentinel cell
 *      computes to 0.0f, GH #372);
 *   - the full output reaches DRAM, not just the cells that happen
 *     to be in L2's writeback queue (fixes the 4 KB truncation, #390). */
#define GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS 24u

/* Byte offset within the channel-semaphore page used for per-op
 * completion releases. The launcher's gpu_write_handoff_v6 sets
 * `semaphore_phys = output_phys` (op 7's final-logits buffer); the
 * channel sema and op 7's logits therefore live in the same 4 KB
 * page. Op 7's logits are 10 fp32 = 40 bytes at offset 0; we put
 * the per-op completion sema at offset 0x800 (2 KB in) so:
 *   - op 7's logits write doesn't clobber the sema release;
 *   - the sema release write doesn't fall outside the launcher's
 *     allocated buffer (4 KB allocation, 2 KB + 4 bytes ≪ 4 KB).
 * If a future launcher allocates the channel-semaphore page smaller
 * than 4 KB, this offset must shrink to match. */
#define GA10B_SEMA_PAGE_OFFSET             0x800u

/* Magic payload value the per-op SEMAPHORE_RELEASE writes on
 * completion. Polled by ga10b_submit_and_poll for an exact match.
 * Pre-cleared to zero each iteration, so any reasonable non-zero
 * sentinel works — picked something distinctive for trace clarity. */
#define GA10B_SEMA_RELEASE_PAYLOAD         0xCAFEDEADu

/* Payload written by the optional pre-launch diagnostic sema in
 * `ga10b_dispatch_v7_pipeline_inline` (#838). The pre-launch sema
 * uses FLUSH_DISABLE=1 so it fires immediately when the host engine
 * processes its method — without waiting for any compute to drain.
 * Both pre- and post-launch semas target the same sema_gpu_va so a
 * single CPU poll discriminates:
 *
 *   poll == 0                    → host engine never processed the
 *                                  pre-sema → PBDMA stuck or method
 *                                  routing broken (subch / class
 *                                  binding wrong, runlist not
 *                                  binding the channel, etc.)
 *   poll == PRELAUNCH (BABE)     → host engine alive, pre-sema fired,
 *                                  but the post-sema never did → GR
 *                                  never drained → compute kernel
 *                                  hangs without latching a fault
 *                                  (#844: TPC/SM internal stall or
 *                                  bad QMD).
 *   poll == RELEASE_PAYLOAD (DEAD) → success path: pre-sema's BABE
 *                                  was overwritten by post-sema's
 *                                  DEAD after the kernel drained.
 *
 * The two payloads are distinct, non-zero, and pattern-recognisable
 * in serial captures. */
#define GA10B_SEMA_PRELAUNCH_PAYLOAD       0xCAFEBABEu

/* Builder for the launch-kernel-with-semaphore pushbuffer. Same QMD
 * dispatch as ga10b_build_launch_kernel_pushbuffer, with a trailing
 * REPORT_SEMAPHORE release that fires `payload` to `sem_gpu_va` after
 * the GPU's compute pipeline has drained for this op.
 *
 * Caller must:
 *   1. Pre-clear the semaphore at sem_gpu_va to a known value
 *      (typically 0) before submission.
 *   2. After GP_PUT advances, poll the semaphore at the corresponding
 *      CPU phys for a value matching `payload` (or any non-zero if
 *      `payload` itself is non-zero and pre-clear was 0).
 *
 * `pb` must point at ≥ GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS uint32_t
 * slots. */
uint32_t ga10b_build_launch_kernel_with_sema_pushbuffer(uint32_t *pb,
                                                         uint64_t qmd_gpu_va,
                                                         uint64_t sem_gpu_va,
                                                         uint32_t payload);

/* Phase 8: launch a pre-uploaded compute kernel.
 *
 * A v7 handoff (the cold channel's pipelines) dispatches its pipeline
 * ops. Otherwise it needs a v3 channel handoff with shader / QMD /
 * output pre-populated: it zeros the output buffer, posts the launch
 * pushbuffer, rings the doorbell, and polls output_phys for
 * GA10B_SMOKETEST_SEM_PAYLOAD. (The v5/v6 multi-op path for handoffs
 * a Linux launcher wrote went with Jetson kexec boot, #1252.)
 *
 * Returns 0 iff the kernel output reads back as the expected
 * payload. Returns -1 if:
 *   - `b` is NULL or state is not CHANNEL_OPEN / METHOD_ACCEPTED;
 *   - `g_handoff.version` is below 3 (v2 channel-only handoff —
 *     Phase 8 needs the v3 kernel-state extension);
 *   - `g_handoff.qmd_gpu_va` or `g_handoff.output_phys` is zero
 *     (v3 handoff is present but its kernel-launch fields were
 *     never populated);
 *   - the payload does not land at `output_phys` within the
 *     2 s poll timeout.
 * On payload-timeout the shared submit helper logs whether PBDMA
 * consumed the pushbuffer, so the caller can tell "GPU didn't see
 * our submit" from "GPU saw it but the shader didn't fire". */
int ga10b_bringup_launch_kernel(struct ga10b_bringup *b);

/* Inline dispatcher: fire a caller-supplied N-element ops_v7 array
 * through the installed channel's QMD pool / pushbuffer / GPFIFO /
 * semaphore. The original `ga10b_dispatch_v7_pipeline` (private)
 * is now a thin wrapper that reads ops from `g_handoff` and calls
 * this — extracted so `slm_oplib_dispatch` (#714) can fire ops
 * built in C memory without a Linux-published pipeline.
 *
 * Caller responsibilities documented at the implementation site
 * in ga10b_bringup.c. Returns 0 on completion within timeout, -1
 * otherwise. */
int ga10b_dispatch_v7_pipeline_inline(struct ga10b_bringup *b,
                                       const struct ga10b_pipeline_op_v7 *ops_v7,
                                       uint32_t n);

/*
 * Top-level runner. Walks phases 1–5 in order, then stops at phase 6
 * with -1: channels come from the cold bring-up (`nvgpu cold`), not
 * from this runner (the Linux-handoff channel step was removed, #1252).
 */
int ga10b_bringup_run(struct ga10b_bringup *b);

/*
 * Read the final pipeline op's output buffer into `out`. Used after a
 * successful ga10b_bringup_launch_kernel() on a v5 handoff to extract
 * the model's classifier output.
 *
 * The buffer copied from is the LAST op's `output_phys` in the v5
 * pipeline_ops array. Per the launcher's convention this is the
 * SENTINEL CELL address (= buffer base + sentinel_cell_idx × 4); for
 * MNIST the final op (AddBias on logits) uses sentinel_cell_idx = 0
 * so the sentinel address equals the logits buffer base, and reading
 * `cap` bytes from it gets the full 10-element fp32 logits vector.
 *
 * Models whose final op picks a non-zero sentinel cell would need a
 * separate "buffer base" carried in the v5 op struct; defer to a
 * follow-up if any such model lands.
 *
 * Returns the number of bytes copied on success, -1 if no v5
 * pipeline is loaded or `out`/`b` is NULL.
 */
int ga10b_bringup_read_pipeline_output(struct ga10b_bringup *b,
                                        void *out, size_t cap);

/*
 * Write `bytes` from caller memory into the GPU's input buffer at the
 * v6 handoff's `input_buf_phys`. Used to swap the model's input tensor
 * at runtime — e.g. classify a different MNIST digit image without
 * rebuilding the pipeline.
 *
 * Cache-clean is issued after the memcpy so the GPU sees the fresh
 * data on the next dispatch. The caller passes `cap` bytes; the
 * kernel rejects writes that exceed `g_handoff.input_buf_size`.
 *
 * Returns the number of bytes written on success, or:
 *   -1 if no v6 handoff is loaded (input_buf_phys == 0)
 *   -2 if `cap` exceeds input_buf_size
 *   -3 if `bytes` or `b` is NULL
 */
int ga10b_bringup_set_input(struct ga10b_bringup *b,
                             const void *bytes, size_t cap);

/*
 * Variant of ga10b_bringup_set_input that builds the input tensor
 * server-side from a single fp32 bit pattern, repeated n_floats
 * times. Avoids transferring multi-KB strings through the serial
 * console (which corrupts NULs and long runs of repeated bytes on
 * the test bench).
 *
 * `value_bits` is the fp32 bit pattern to splat (e.g. 0x3F800000
 * = +1.0f, 0xBF800000 = -1.0f, 0x3F000000 = +0.5f). `n_floats`
 * must be ≤ input_buf_size / 4.
 *
 * Returns bytes written on success, or:
 *   -1 if no v6 handoff is loaded (input_buf_phys == 0)
 *   -2 if n_floats × 4 exceeds input_buf_size
 *   -3 if `b` is NULL
 */
int ga10b_bringup_set_input_fill(struct ga10b_bringup *b,
                                  uint32_t value_bits, uint32_t n_floats);

#endif /* GPU_NVIDIA_GA10B_BRINGUP_H */
