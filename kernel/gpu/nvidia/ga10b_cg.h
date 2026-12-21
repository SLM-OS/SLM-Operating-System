/*
 * ga10b_cg.h - GA10B clock gating (#1543).
 *
 * After reset every GA10B block runs with its second-level (SLCG) and
 * block-level (BLCG) clock gating off, so an idle GPU keeps clocking.
 * nvgpu writes "prod" values that turn it on at every power-on; this
 * module writes the same values, reads them back, and can put the
 * values found before the first write back for an A/B measurement.
 *
 * No GA10B gating register is in the GR context: none is in the
 * netlist's ctxreg or sw_ctx_load lists. A context switch or a context
 * reload (recovery level 1) therefore keeps the values; a reset of the
 * unit that holds them does not, hence the scopes below.
 *
 * All access goes through struct ga10b_gpu_ops, so the host tests
 * (host-tools/gsp-harness/test_ga10b_cg.c) run the code unchanged. The
 * caller serializes: ga10b_cold.c holds cold_running.
 */
#ifndef GPU_NVIDIA_GA10B_CG_H
#define GPU_NVIDIA_GA10B_CG_H

#include <stdbool.h>
#include <stdint.h>

#include "ga10b_chan.h"   /* struct ga10b_gpu_ops, struct ga10b_reg_write */

#define GA10B_CG_WRITES 166u
#define GA10B_CG_GROUPS 30u

/* What has to be reset for a group to lose its values. GR is the set
 * nvgpu reloads after each GR engine reset
 * (nvgpu_cg_init_gr_load_gating_prod): it includes bus, xbar, perf and
 * hshub registers, which a GR reset may leave alone; writing them again
 * is harmless. */
#define GA10B_CG_SCOPE_UNIT 0x1u
#define GA10B_CG_SCOPE_GR   0x2u
#define GA10B_CG_SCOPE_GSP  0x4u
#define GA10B_CG_SCOPE_ALL  0x7u

struct ga10b_cg_group {
    const char *name;       /* nvgpu's ga10b_<name>_load_gating_prod */
    uint16_t first;         /* index into ga10b_cg_writes */
    uint16_t count;
    uint32_t scope;         /* one GA10B_CG_SCOPE_* bit */
};

extern const struct ga10b_reg_write ga10b_cg_writes[GA10B_CG_WRITES];
extern const struct ga10b_cg_group ga10b_cg_groups[GA10B_CG_GROUPS];

struct ga10b_cg_state {
    bool saved;             /* reset_val is filled in */
    bool on;                /* the prod values are the wanted ones */
    uint32_t reset_val[GA10B_CG_WRITES];
};

#define GA10B_CG_CHECK_LIST 8u

/* Read-back of the wanted values. A register that answers with PRI
 * poison is counted as unreadable, not as a mismatch. */
struct ga10b_cg_check {
    uint32_t match, differ, unreadable;
    uint32_t listed;        /* entries of bad[] in use */
    struct { uint32_t offset, want, got; } bad[GA10B_CG_CHECK_LIST];
};

/* Save the current values (first call only) and write every prod value.
 * Returns the number of registers written. */
unsigned ga10b_cg_enable(const struct ga10b_gpu_ops *ops, struct ga10b_cg_state *st);

/* Write the saved values back, last register first. A register whose
 * saved value is PRI poison is left alone. Returns the number written,
 * 0 when nothing was saved. */
unsigned ga10b_cg_disable(const struct ga10b_gpu_ops *ops, struct ga10b_cg_state *st);

/* After a reset of the units in `scope`: write their prod values again
 * if gating is on. With gating off the reset has left the values that
 * "off" wants. Returns the number written. */
unsigned ga10b_cg_reload(const struct ga10b_gpu_ops *ops, const struct ga10b_cg_state *st,
                         uint32_t scope);

/* Compare the registers in `scope` with the wanted values: prod when
 * on, saved when off. Reads only. All zero before the first enable. */
void ga10b_cg_verify(const struct ga10b_gpu_ops *ops, const struct ga10b_cg_state *st,
                     uint32_t scope, struct ga10b_cg_check *out);

#endif /* GPU_NVIDIA_GA10B_CG_H */
