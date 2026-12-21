/*
 * ga10b_cg.c - GA10B clock gating: write, check and undo nvgpu's prod
 * values (#1543). See ga10b_cg.h; the values are in ga10b_cg_table.c.
 */

#include "ga10b_cg.h"

unsigned ga10b_cg_enable(const struct ga10b_gpu_ops *ops, struct ga10b_cg_state *st)
{
    if (!st->saved) {
        /* All reads before the first write, so no saved value can be one
         * this function wrote. */
        for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
            st->reset_val[i] = ops->rd32(ops->ctx, ga10b_cg_writes[i].offset);
        }
        st->saved = true;
    }
    st->on = true;
    return ga10b_cg_reload(ops, st, GA10B_CG_SCOPE_ALL);
}

unsigned ga10b_cg_disable(const struct ga10b_gpu_ops *ops, struct ga10b_cg_state *st)
{
    if (!st->saved) return 0;
    st->on = false;
    unsigned n = 0;
    for (unsigned i = GA10B_CG_WRITES; i-- > 0;) {
        if (ga10b_cold_is_pri_poison(st->reset_val[i])) continue;
        ops->wr32(ops->ctx, ga10b_cg_writes[i].offset, st->reset_val[i]);
        n++;
    }
    return n;
}

unsigned ga10b_cg_reload(const struct ga10b_gpu_ops *ops, const struct ga10b_cg_state *st,
                         uint32_t scope)
{
    if (!st->on) return 0;
    unsigned n = 0;
    for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        if ((grp->scope & scope) == 0u) continue;
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            ops->wr32(ops->ctx, ga10b_cg_writes[i].offset, ga10b_cg_writes[i].value);
            n++;
        }
    }
    return n;
}

void ga10b_cg_verify(const struct ga10b_gpu_ops *ops, const struct ga10b_cg_state *st,
                     uint32_t scope, struct ga10b_cg_check *out)
{
    *out = (struct ga10b_cg_check){ 0 };
    if (!st->saved) return;
    for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        if ((grp->scope & scope) == 0u) continue;
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            uint32_t off = ga10b_cg_writes[i].offset;
            uint32_t want = st->on ? ga10b_cg_writes[i].value : st->reset_val[i];
            uint32_t got = ops->rd32(ops->ctx, off);
            if (ga10b_cold_is_pri_poison(got)) {
                out->unreadable++;
                continue;
            }
            if (got == want) {
                out->match++;
                continue;
            }
            out->differ++;
            if (out->listed < GA10B_CG_CHECK_LIST) {
                out->bad[out->listed].offset = off;
                out->bad[out->listed].want = want;
                out->bad[out->listed].got = got;
                out->listed++;
            }
        }
    }
}
