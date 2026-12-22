/*
 * ga10b_cold.h - GA10B bring-up from cold, without Linux (#1088).
 *
 * After a UEFI-direct boot nothing has initialised the GPU: nvgpu
 * never ran, so the PRI ring is down, engines sit in reset, no ACR
 * has run on the GSP and FECS/GPCCS hold no ucode. This module
 * brings all of that up, following
 * nvgpu's nvgpu_finalize_poweron (L4T R36.4.x) step by step. The
 * order and register values were cross-checked against an MMIO trace
 * of nvgpu's first power-on on jetson-nano-2 (see ga10b_cold.c).
 *
 * Steps run in order; each one records itself as done so a shell
 * retry (`nvgpu cold`) resumes after the last step that succeeded.
 */
#ifndef GPU_NVIDIA_GA10B_COLD_H
#define GPU_NVIDIA_GA10B_COLD_H

#include <stdint.h>
#include <stdbool.h>

enum ga10b_cold_step {
    GA10B_COLD_NONE = 0,
    GA10B_COLD_POWER,       /* BPMP: GPU partition on, clocks enabled */
    GA10B_COLD_PRI,         /* PRI ring enumerated, PBUS interrupts set */
    GA10B_COLD_ENGINES,     /* engines out of reset, GR reset cycled */
    GA10B_COLD_FB,          /* FB/MMU: sysmem flush + MMU debug pages */
    GA10B_COLD_GR_HW,       /* GR non-ctx register loads from the netlist */
    GA10B_COLD_ACR,         /* ACR on the GSP loads PMU/FECS/GPCCS into WPR */
    GA10B_COLD_PMU,         /* LS PMU RTOS booted, INIT message received */
    GA10B_COLD_FALCONS,     /* FECS/GPCCS started, ctxsw ucode ready */
    GA10B_COLD_GR_INIT,     /* GR/FB/LTC/CE setup nvgpu does after start */
    GA10B_COLD_GOLDEN,      /* golden GR context image saved by FECS */
    GA10B_COLD_CHANNEL,     /* TSG + channel on the runlist, handoff installed */
    GA10B_COLD_MNIST,       /* MNIST v7 pipeline built on the channel */
    GA10B_COLD_POLICIES,    /* sched/eviction pipelines + operator library (#1092) */
    GA10B_COLD_STEP_COUNT,
};

/* Returned by ga10b_cold_run when another caller (boot, or a second
 * shell session) is already running the sequence. */
#define GA10B_COLD_ERR_BUSY (-100)

/* Run every step after the last completed one, up to and including
 * `last`. Returns 0 when `last` is reached, the negative number of
 * the step that failed, or GA10B_COLD_ERR_BUSY. Not reentrant: a
 * concurrent call returns GA10B_COLD_ERR_BUSY instead of driving the
 * hardware sequence twice. */
int ga10b_cold_run(enum ga10b_cold_step last);

/* Highest step completed so far (GA10B_COLD_NONE before any). */
enum ga10b_cold_step ga10b_cold_progress(void);

/* Short name for a step, for logs and the shell. */
const char *ga10b_cold_step_name(enum ga10b_cold_step step);

/* ---- Recovery after a GPU step timeout (#1171) ---- */

struct ga10b_cold_recovery {
    int rc;                 /* 0: the channel works again (probe passed) */
    int level;              /* last level tried: 1 channel reset, 2 GR engine reset */
    int l1_rc, l2_rc;       /* per level: 0, or the step that failed */
    uint32_t l1_us, l2_us, probe_us;
    uint32_t latched;       /* an error was latched at the start */
    uint32_t probe_failed;  /* ga10b_bringup_probe_channel: 1 host, 2 compute */
    uint32_t evict_failed;
    /* State when recovery started (and CHRAM before level 2 / at the end). */
    uint32_t chram, chram_l2, chram_after;
    uint32_t eng_status0, pbdma_status, pbdma_intr0;
    uint32_t gr_status, gr_intr, gr_exception;
    uint32_t fecs_mb0, fecs_mb6;
    uint32_t fault_status, fault_info, fault_addr_lo;
    uint32_t chan_flags;        /* GA10B_CHAN_RESET_* used */
    uint32_t cg_written;        /* clock-gating registers written at the end (#1543) */
    uint32_t cg_differ;         /* ... and how many do not read back as they should */
    /* When the probe failed: where the channel stood. */
    uint32_t eng_status_fail, pbdma_status_fail, gr_status_fail;
    uint32_t fecs_mb0_fail, fecs_mb6_fail, fecs_ctx_fail;
};

/* Recovery options: GA10B_CHAN_RESET_* bits for the channel reset, plus
 * CLEAR_FIRST. The default re-enables the channel without a forced
 * context reload: a reload still pending when the GR engine is reset
 * leaves the TSG marked as on the engine and the channel never runs
 * again (jetson-nano-2, 2026-11-08; ADR 0006). The other bits are kept
 * for `nvgpu cold recover opts <n>` experiments. */
#define GA10B_COLD_RECOVER_CLEAR_FIRST  0x100u  /* clear latched MMU/PBDMA/runlist state first */
#define GA10B_COLD_RECOVER_DEFAULT_OPTS 0x2u   /* GA10B_CHAN_RESET_NO_RELOAD */
void ga10b_cold_recover_set_opts(uint32_t opts);
uint32_t ga10b_cold_recover_get_opts(void);

/* Bring the cold channel back after a timed-out or faulted step. Task
 * context, IRQs on, no spinlock held; the caller has shut every other
 * dispatcher out first (slm_ffi.c). `level`: 0 tries level 1, then level 2
 * if level 1 fails; 1 level 1 only; 2 level 2 only.
 * Returns 0 when the probe passed, else a negative code (also in r->rc).
 * Prints nothing: the caller prints one line from `r`. */
int ga10b_cold_recover(int level, struct ga10b_cold_recovery *r);

/* ---- Clock gating (#1543, ga10b_cg.h) ----
 *
 * ga10b_cold_run turns it on when the bring-up is over. These return 0,
 * GA10B_COLD_ERR_BUSY while a bring-up step or a recovery runs, or -1
 * when it has not been turned on since boot; ga10b_cold_cg_set(true) then
 * turns it on if the channel step is done. They print nothing. */
struct ga10b_cg_check;

/* Write nvgpu's values, or put the values from before the first write
 * back. `*written`: registers written. The caller keeps GPU work out
 * (dispatch lock and slm_prog_vm_lock). */
int ga10b_cold_cg_set(bool on, unsigned *written);

/* Whether gating is on, and a read-back of every gating register. */
int ga10b_cold_cg_status(bool *on, struct ga10b_cg_check *c);

/* After a GSP falcon reset (`nvgpu acr`): the GSP's gating registers. */
int ga10b_cold_cg_after_gsp_reset(void);

/* One BAR0 register write of a generated init table. */
struct ga10b_reg_write {
    uint32_t offset;
    uint32_t value;
};

/* Constant GR programming after FECS start (ga10b_gr_init_table.c). */
extern const struct ga10b_reg_write ga10b_gr_init_support_writes[];
extern const unsigned ga10b_gr_init_support_writes_count;

/* ---- Pure helpers (host-testable) ---- */

/* ACR image fits the GSP falcon: lengths are multiples of 4, the code
 * fits IMEM, and data + manifest fit DMEM (summed in 64 bits). */
static inline bool ga10b_cold_acr_image_fits(uint32_t code_len, uint32_t data_len,
                                             uint32_t manifest_len,
                                             uint32_t imem_size, uint32_t dmem_size)
{
    if ((code_len | data_len | manifest_len) & 3u) return false;
    if (code_len > imem_size) return false;
    return (uint64_t)data_len + manifest_len <= dmem_size;
}

/* NV_PFB_PRI_MMU_DEBUG_WR/RD value for a 4 KB-aligned sysmem page:
 * address >> 12 in bits 31:4, aperture SYS_MEM_NONCOHERENT (3), VOL=0
 * (fb_mmu_debug_wr_addr_f / _aperture_sys_mem_ncoh_f). */
static inline uint32_t ga10b_cold_mmu_debug_val(uint64_t phys)
{
    return (uint32_t)(((phys >> 12) & 0x0FFFFFFFu) << 4) | 0x3u;
}

/* PRI ring "start results" register: connectivity field (bit 0) reads
 * 1 when enumeration passed (pri_ringmaster_start_results_connectivity). */
static inline bool ga10b_cold_pri_start_passed(uint32_t start_results)
{
    return (start_results & 0x1u) == 0x1u;
}

/* NV_FUSE_STATUS_OPT_GPC (BAR0 0x820c1c): bit n set = GPC n is
 * floorswept. Its gpcNclk is then not provided by BPMP (enabling it
 * returns -EINVAL), matching nvgpu's ga10b_tegra_is_clock_available. */
static inline bool ga10b_cold_gpc_present(uint32_t fuse_status_opt_gpc,
                                          unsigned gpc)
{
    return (fuse_status_opt_gpc & (1u << gpc)) == 0u;
}

/* NV_PTOP_DEVICE_INFO2 row 1 of an engine entry: reset_id in bits
 * 7:0 (top_device_info2_dev_reset_id_v). Its PMC_DEVICE_ENABLE bit is
 * register reset_id / 32, bit reset_id % 32. */
static inline uint32_t ga10b_cold_reset_id_mask(uint32_t reset_id)
{
    return 1u << (reset_id % 32u);
}

/* An error latched when recovery starts: an MMU fault (FAULT_STATUS
 * valid, bit 31, or FAULT_INFO valid, bit 31), the channel's ENG_FAULTED
 * (CHRAM bit 5), or a pending GR interrupt or exception. nvgpu resets the
 * engine after every MMU fault. Recorded in the recovery log only: level
 * 1 is still tried first, because `nvgpu cold check` leaves an MMU fault
 * latched on a healthy channel (see ga10b_cold_recover). */
static inline bool ga10b_cold_recover_needs_engine_reset(uint32_t chram, uint32_t fault_status,
                                                        uint32_t fault_info, uint32_t gr_intr,
                                                        uint32_t gr_exception)
{
    return (chram & (1u << 5)) != 0u || (fault_status & 0x80000000u) != 0u ||
           (fault_info & 0x80000000u) != 0u || gr_intr != 0u || gr_exception != 0u;
}

/* Turn clock gating on at the end of this ga10b_cold_run? Once per boot
 * (`saved`), when the last step ran or a step failed, and only with the
 * channel built: by then every unit in the gating table is up and no
 * later step resets one. A pipeline step (mnist, policies) that failed
 * does not hold it back. */
static inline bool ga10b_cold_cg_due(int rc, enum ga10b_cold_step last,
                                     enum ga10b_cold_step done, bool saved)
{
    bool over = rc != 0 || last == (enum ga10b_cold_step)(GA10B_COLD_STEP_COUNT - 1);
    return over && !saved && done >= GA10B_COLD_CHANNEL;
}

/* May `nvgpu cold cg on|off` write? Once gating has been on (`saved`),
 * yes. Before, only "on", and only with the channel built: a bring-up
 * that the shell ran up to `channel` ends without turning it on. */
static inline bool ga10b_cold_cg_settable(bool on, bool saved, enum ga10b_cold_step done)
{
    return saved || (on && done >= GA10B_COLD_CHANNEL);
}

/* A PRI read that the ring could not route returns a 0xbadfXXXX
 * poison value instead of faulting. */
static inline bool ga10b_cold_is_pri_poison(uint32_t v)
{
    return (v & 0xFFFF0000u) == 0xBADF0000u;
}

#endif /* GPU_NVIDIA_GA10B_COLD_H */
