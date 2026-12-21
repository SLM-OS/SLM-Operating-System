/*
 * test_ga10b_cg.c - GA10B clock gating (#1543): the register table
 * against nvgpu's groups, and ga10b_cg.c against a simulated register
 * file (enable, read-back, off, and the reload after a GR or GSP reset).
 *
 * $GA10B_NVGPU_TRACE, when that file exists, is the nvgpu power-on trace
 * the table was generated from (local reference library, not in the
 * repository). The table is then compared with it write by write; without it only the
 * pinned group list and checksums below hold the values.
 *
 * Wired into `make test-ga10b-cg`.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ga10b_cg.h"

static int failures;

#define REQUIRE(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

/* ---- The table ---- */

/* nvgpu's gating functions that write on this part, with the number of
 * distinct registers each one writes, counted in the trace. `sum` is
 * sum(offset + 3 * value) mod 2^32 over the group. */
static const struct { const char *name; unsigned count; uint32_t sum; uint32_t scope; } nvgpu_groups[] = {
    { "slcg_priring",      1, 0x001200a8u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_fbp",  1, 0x00128048u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_gpc",  1, 0x00124048u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_sys",  1, 0x00122048u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_fbp",       2, 0x002494a0u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_gpc",       2, 0x00244ca0u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_sys",       1, 0x00122250u, GA10B_CG_SCOPE_UNIT },
    { "slcg_timer",        1, 0x00009600u, GA10B_CG_SCOPE_UNIT },
    { "slcg_ce2",          1, 0x00104204u, GA10B_CG_SCOPE_UNIT },
    { "slcg_fb",           2, 0x00233e10u, GA10B_CG_SCOPE_UNIT },
    { "blcg_fb",           3, 0x00357c3eu, GA10B_CG_SCOPE_UNIT },
    { "slcg_bus",          1, 0x00001c04u, GA10B_CG_SCOPE_GR },
    { "slcg_chiplet",      2, 0x0021c1f8u, GA10B_CG_SCOPE_GR },
    { "slcg_gr",          53, 0xc356a532u, GA10B_CG_SCOPE_GR },
    { "slcg_perf",         4, 0x0093528cu, GA10B_CG_SCOPE_GR },
    { "slcg_xbar",         5, 0x00630460u, GA10B_CG_SCOPE_GR },
    { "slcg_hshub",        3, 0x0000d7dcu, GA10B_CG_SCOPE_GR },
    { "blcg_bus",          1, 0x00001cc6u, GA10B_CG_SCOPE_GR },
    { "blcg_gr",          55, 0xce55c436u, GA10B_CG_SCOPE_GR },
    { "blcg_xbar",         5, 0x00690872u, GA10B_CG_SCOPE_GR },
    { "blcg_hshub",        3, 0x0007ac22u, GA10B_CG_SCOPE_GR },
    { "slcg_gsp",          4, 0x005024c6u, GA10B_CG_SCOPE_GSP },
    { "slcg_ltc",          2, 0x002fc3acu, GA10B_CG_SCOPE_UNIT },
    { "blcg_ltc",          4, 0x005f8b48u, GA10B_CG_SCOPE_UNIT },
    { "slcg_ctrl",         1, 0x00b66a00u, GA10B_CG_SCOPE_UNIT },
    { "slcg_pmu",          3, 0x003e09dcu, GA10B_CG_SCOPE_UNIT },
    { "blcg_pmu",          1, 0x0010ab3fu, GA10B_CG_SCOPE_UNIT },
    { "slcg_therm",        1, 0x000206b8u, GA10B_CG_SCOPE_UNIT },
    { "blcg_ce",           1, 0x001288ccu, GA10B_CG_SCOPE_UNIT },
    { "elcg_ce",           1, 0x00104047u, GA10B_CG_SCOPE_UNIT },
};
#define NVGPU_GROUPS (sizeof(nvgpu_groups) / sizeof(nvgpu_groups[0]))

static void test_table_groups(void)
{
    REQUIRE(NVGPU_GROUPS == GA10B_CG_GROUPS);
    unsigned first = 0;
    for (unsigned g = 0; g < GA10B_CG_GROUPS && g < NVGPU_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        uint32_t sum = 0;
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            sum += ga10b_cg_writes[i].offset + 3u * ga10b_cg_writes[i].value;
        }
        /* Contiguous: every write belongs to exactly one group. */
        REQUIRE(grp->first == first);
        first += grp->count;
        if (strcmp(grp->name, nvgpu_groups[g].name) != 0 || grp->count != nvgpu_groups[g].count ||
            grp->scope != nvgpu_groups[g].scope || sum != nvgpu_groups[g].sum) {
            fprintf(stderr, "FAIL group %u: table %s count %u scope %u sum 0x%08x, "
                    "nvgpu %s count %u scope %u sum 0x%08x\n", g, grp->name,
                    (unsigned)grp->count, (unsigned)grp->scope, (unsigned)sum,
                    nvgpu_groups[g].name, nvgpu_groups[g].count,
                    (unsigned)nvgpu_groups[g].scope, (unsigned)nvgpu_groups[g].sum);
            failures++;
        }
    }
    REQUIRE(first == GA10B_CG_WRITES);
}

static void test_table_offsets(void)
{
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
        uint32_t off = ga10b_cg_writes[i].offset;
        REQUIRE((off & 3u) == 0u);
        REQUIRE(off != 0u && off < 0x1000000u);          /* GPU BAR0: 16 MB */
        for (unsigned j = i + 1u; j < GA10B_CG_WRITES; j++) {
            if (ga10b_cg_writes[j].offset == off) {
                fprintf(stderr, "FAIL offset 0x%06x is in the table twice\n", (unsigned)off);
                failures++;
            }
        }
        /* The other table the bring-up writes. It carries the ELCG mode
         * and idle filters, which must not be duplicated here. */
        for (unsigned j = 0; j < ga10b_gr_init_support_writes_count; j++) {
            if (ga10b_gr_init_support_writes[j].offset == off) {
                fprintf(stderr, "FAIL offset 0x%06x is in the GR init table too\n",
                        (unsigned)off);
                failures++;
            }
        }
    }
    /* therm_gate_ctrl(0): engine clock automatic, filters as nvgpu's. */
    unsigned elcg = 0;
    for (unsigned j = 0; j < ga10b_gr_init_support_writes_count; j++) {
        if (ga10b_gr_init_support_writes[j].offset == 0x020200u) {
            elcg++;
            REQUIRE(ga10b_gr_init_support_writes[j].value == 0x220a2655u);
        }
    }
    REQUIRE(elcg == 1u);
}

/* Every *_load_gating_prod write of the trace is in the table with the
 * same value and group, and the table has nothing else. */
static void test_table_against_trace(const char *path)
{
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) {
        printf("SKIP: nvgpu trace not present, table checked against the pinned groups only\n");
        return;
    }
    bool seen[GA10B_CG_WRITES] = { false };
    char line[512];
    unsigned writes = 0;
    while (fgets(line, sizeof(line), f)) {
        const char *w = strstr(line, ": W ");
        unsigned off, val;
        char fn[96];
        if (!w || !strstr(w, "_load_gating_prod") ||
            sscanf(w, ": W %x %x %95s", &off, &val, fn) != 3) {
            continue;
        }
        writes++;
        unsigned i = 0;
        while (i < GA10B_CG_WRITES && ga10b_cg_writes[i].offset != off) i++;
        if (i == GA10B_CG_WRITES || ga10b_cg_writes[i].value != val) {
            fprintf(stderr, "FAIL trace write 0x%06x = 0x%08x (%s) %s\n", off, val, fn,
                    i == GA10B_CG_WRITES ? "is not in the table" : "has another value there");
            failures++;
            continue;
        }
        seen[i] = true;
        for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
            const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
            if (i < grp->first || i >= (unsigned)grp->first + grp->count) continue;
            char want[96];
            snprintf(want, sizeof(want), "ga10b_%s_load_gating_prod", grp->name);
            REQUIRE(strcmp(want, fn) == 0);
        }
    }
    fclose(f);
    REQUIRE(writes >= GA10B_CG_WRITES);
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) REQUIRE(seen[i]);
    printf("table matches the nvgpu trace (%u gating writes, %u registers)\n", writes,
           GA10B_CG_WRITES);
}

/* ---- The code, on a simulated BAR0 ---- */

static uint32_t regs[0x1000000u / 4u];
static unsigned n_wr, n_rd;
static uint32_t stuck_off, poison_off;     /* 0: none */

static uint32_t sim_rd(void *ctx, uint32_t off)
{
    (void)ctx;
    n_rd++;
    return off == poison_off ? 0xbadf5040u : regs[off / 4u];
}

static void sim_wr(void *ctx, uint32_t off, uint32_t v)
{
    (void)ctx;
    n_wr++;
    if (off != stuck_off) regs[off / 4u] = v;
}

static const struct ga10b_gpu_ops ops = { .rd32 = sim_rd, .wr32 = sim_wr };
static struct ga10b_cg_state st;

/* A distinct value per register, and never the prod one. */
static uint32_t reset_value(unsigned i)
{
    return ~ga10b_cg_writes[i].value ^ (i << 4);
}

static void unit_reset(uint32_t scope)
{
    for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        if ((grp->scope & scope) == 0u) continue;
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            regs[ga10b_cg_writes[i].offset / 4u] = reset_value(i);
        }
    }
}

static void power_on(void)
{
    memset(&st, 0, sizeof(st));
    stuck_off = poison_off = 0;
    unit_reset(GA10B_CG_SCOPE_ALL);
    n_wr = n_rd = 0;
}

static bool all_prod(void)
{
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
        if (regs[ga10b_cg_writes[i].offset / 4u] != ga10b_cg_writes[i].value) return false;
    }
    return true;
}

static bool all_reset(void)
{
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
        if (regs[ga10b_cg_writes[i].offset / 4u] != reset_value(i)) return false;
    }
    return true;
}

static void test_enable_disable(void)
{
    struct ga10b_cg_check c;
    power_on();

    /* Nothing saved: off and the read-back touch no register. */
    REQUIRE(ga10b_cg_disable(&ops, &st) == 0u);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(n_wr == 0u && n_rd == 0u && c.match == 0u && c.differ == 0u);

    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES);
    REQUIRE(st.on && all_prod());
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES && c.differ == 0u && c.unreadable == 0u);

    /* On again must not take the prod values for the reset ones. */
    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES);
    REQUIRE(ga10b_cg_disable(&ops, &st) == GA10B_CG_WRITES);
    REQUIRE(!st.on && all_reset());
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES && c.differ == 0u);

    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES);
    REQUIRE(all_prod());
}

static void test_read_back(void)
{
    struct ga10b_cg_check c;
    power_on();
    stuck_off = ga10b_cg_writes[40].offset;
    poison_off = ga10b_cg_writes[7].offset;
    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES - 2u && c.differ == 1u && c.unreadable == 1u);
    REQUIRE(c.listed == 1u && c.bad[0].offset == stuck_off &&
            c.bad[0].want == ga10b_cg_writes[40].value && c.bad[0].got == reset_value(40));
    /* Poison is not a value to write back. */
    regs[poison_off / 4u] = 0x1234u;
    REQUIRE(ga10b_cg_disable(&ops, &st) == GA10B_CG_WRITES - 1u);
    REQUIRE(regs[poison_off / 4u] == 0x1234u);

    /* The list is bounded, the count is not. */
    power_on();
    (void)ga10b_cg_enable(&ops, &st);
    unit_reset(GA10B_CG_SCOPE_ALL);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.differ == GA10B_CG_WRITES && c.listed == GA10B_CG_CHECK_LIST);
}

static void test_reload_after_reset(void)
{
    struct ga10b_cg_check c;
    /* What nvgpu loads after a GR reset: trace lines 385-516. */
    const unsigned gr_writes = 132u;
    power_on();
    (void)ga10b_cg_enable(&ops, &st);

    unit_reset(GA10B_CG_SCOPE_GR);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_GR, &c);
    REQUIRE(c.differ == gr_writes && c.match == 0u);
    n_wr = 0;
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_GR) == gr_writes);
    REQUIRE(n_wr == gr_writes && all_prod());

    /* Every register inside GR itself is in the GR scope. */
    for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            uint32_t off = ga10b_cg_writes[i].offset;
            if (off >= 0x400000u && off < 0x420000u) REQUIRE(grp->scope == GA10B_CG_SCOPE_GR);
        }
    }

    unit_reset(GA10B_CG_SCOPE_GSP);
    REQUIRE(!all_prod());
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_GSP) == 4u);
    REQUIRE(all_prod());

    /* Switched off by hand: a recovery leaves it off. */
    (void)ga10b_cg_disable(&ops, &st);
    unit_reset(GA10B_CG_SCOPE_GR);
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_GR) == 0u);
    REQUIRE(all_reset());
}

int main(void)
{
    test_table_groups();
    test_table_offsets();
    test_table_against_trace(getenv("GA10B_NVGPU_TRACE"));
    test_enable_disable();
    test_read_back();
    test_reload_after_reset();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("All GA10B clock-gating tests passed\n");
    return 0;
}
