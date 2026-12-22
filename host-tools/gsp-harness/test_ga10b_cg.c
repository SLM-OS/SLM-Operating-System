/*
 * test_ga10b_cg.c - GA10B clock gating (#1543): the register table
 * against nvgpu's groups, and ga10b_cg.c against a simulated register
 * file (enable, read-back, off, the reload after a GSP reset, and a
 * recovery run with the clocks ungated).
 *
 * $GA10B_NVGPU_TRACE, when that file exists, is the nvgpu power-on trace
 * the table was generated from (local reference library, not in the
 * repository). The table is then compared with it write by write; without
 * it the pinned group list and hashes below hold the values.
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

/* FNV-1a over the words offset, value of each row in turn, so that a
 * change of order or a swap of two values changes it. */
static uint32_t rows_hash(const struct ga10b_reg_write *w, unsigned n)
{
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) {
        h = (h ^ w[i].offset) * 16777619u;
        h = (h ^ w[i].value) * 16777619u;
    }
    return h;
}

/* nvgpu's gating functions that write on this part, with the number of
 * distinct registers each one writes and the rows_hash of those writes,
 * both computed from the trace and not from the table. */
static const struct { const char *name; unsigned count; uint32_t hash; uint32_t scope; } nvgpu_groups[] = {
    { "slcg_priring",      1, 0x4ede83b5u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_fbp",  1, 0xd1f950d5u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_gpc",  1, 0xadc810d5u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_ctrl_sys",  1, 0x5e7af0d5u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_fbp",       2, 0x988f5595u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_gpc",       2, 0xb635ed95u, GA10B_CG_SCOPE_UNIT },
    { "slcg_rs_sys",       1, 0x9383961du, GA10B_CG_SCOPE_UNIT },
    { "slcg_timer",        1, 0xa7a6b5cdu, GA10B_CG_SCOPE_UNIT },
    { "slcg_ce2",          1, 0x766bc029u, GA10B_CG_SCOPE_UNIT },
    { "slcg_fb",           2, 0xd888928du, GA10B_CG_SCOPE_UNIT },
    { "blcg_fb",           3, 0x20248ccfu, GA10B_CG_SCOPE_UNIT },
    { "slcg_bus",          1, 0x34093229u, GA10B_CG_SCOPE_GR },
    { "slcg_chiplet",      2, 0x65eb6565u, GA10B_CG_SCOPE_GR },
    { "slcg_gr",          53, 0x5f0e94f3u, GA10B_CG_SCOPE_GR },
    { "slcg_perf",         4, 0xca47e389u, GA10B_CG_SCOPE_GR },
    { "slcg_xbar",         5, 0x74d7163du, GA10B_CG_SCOPE_GR },
    { "slcg_hshub",        3, 0x13a95e29u, GA10B_CG_SCOPE_GR },
    { "blcg_bus",          1, 0x0a137d67u, GA10B_CG_SCOPE_GR },
    { "blcg_gr",          55, 0xa760fc05u, GA10B_CG_SCOPE_GR },
    { "blcg_xbar",         5, 0x8cb444b3u, GA10B_CG_SCOPE_GR },
    { "blcg_hshub",        3, 0xebd933b7u, GA10B_CG_SCOPE_GR },
    { "slcg_gsp",          4, 0xd18b497fu, GA10B_CG_SCOPE_GSP },
    { "slcg_ltc",          2, 0x593f53a9u, GA10B_CG_SCOPE_UNIT },
    { "blcg_ltc",          4, 0xba030abdu, GA10B_CG_SCOPE_UNIT },
    { "slcg_ctrl",         1, 0xd6bd81cdu, GA10B_CG_SCOPE_UNIT },
    { "slcg_pmu",          3, 0xff037c29u, GA10B_CG_SCOPE_UNIT },
    { "blcg_pmu",          1, 0xc8f8ae9eu, GA10B_CG_SCOPE_UNIT },
    { "slcg_therm",        1, 0x50a15845u, GA10B_CG_SCOPE_UNIT },
    { "blcg_ce",           1, 0x4ad7a241u, GA10B_CG_SCOPE_UNIT },
    { "elcg_ce",           1, 0xefd85256u, GA10B_CG_SCOPE_UNIT },
};
#define NVGPU_GROUPS (sizeof(nvgpu_groups) / sizeof(nvgpu_groups[0]))

static void test_table_groups(void)
{
    REQUIRE(NVGPU_GROUPS == GA10B_CG_GROUPS);
    unsigned first = 0;
    for (unsigned g = 0; g < GA10B_CG_GROUPS && g < NVGPU_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        /* Contiguous: every write belongs to exactly one group. */
        REQUIRE(grp->first == first);
        first += grp->count;
        if (first > GA10B_CG_WRITES) break;
        uint32_t hash = rows_hash(&ga10b_cg_writes[grp->first], grp->count);
        if (strcmp(grp->name, nvgpu_groups[g].name) != 0 || grp->count != nvgpu_groups[g].count ||
            grp->scope != nvgpu_groups[g].scope || hash != nvgpu_groups[g].hash) {
            fprintf(stderr, "FAIL group %u: table %s count %u scope %u hash 0x%08x, "
                    "nvgpu %s count %u scope %u hash 0x%08x\n", g, grp->name,
                    (unsigned)grp->count, (unsigned)grp->scope, (unsigned)hash,
                    nvgpu_groups[g].name, nvgpu_groups[g].count,
                    (unsigned)nvgpu_groups[g].scope, (unsigned)nvgpu_groups[g].hash);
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
         * and the idle filters of 0x020200-0x020214, which must not be
         * duplicated here. */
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

/* The bits that read back as 0: each row names a register of the table
 * once, and only bits that are written as 1 there. The hash pins the
 * hardware read-back the list came from. */
static uint32_t zero_bits_of(uint32_t off)
{
    for (unsigned k = 0; k < GA10B_CG_ZERO_BITS; k++) {
        if (ga10b_cg_zero_bits[k].offset == off) return ga10b_cg_zero_bits[k].value;
    }
    return 0;
}

static void test_zero_bits(void)
{
    REQUIRE(rows_hash(ga10b_cg_zero_bits, GA10B_CG_ZERO_BITS) == 0x7a55d1ddu);
    unsigned found = 0;
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
        uint32_t z = zero_bits_of(ga10b_cg_writes[i].offset);
        if (z != 0u) found++;
        REQUIRE((z & ~ga10b_cg_writes[i].value) == 0u);
    }
    REQUIRE(found == GA10B_CG_ZERO_BITS);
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
    const int failures_before = failures;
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
    if (failures != failures_before) return;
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

/* As the chip: some bits always read 0. */
static void sim_wr(void *ctx, uint32_t off, uint32_t v)
{
    (void)ctx;
    n_wr++;
    if (off != stuck_off) regs[off / 4u] = v & ~zero_bits_of(off);
}

static const struct ga10b_gpu_ops ops = { .rd32 = sim_rd, .wr32 = sim_wr };
static struct ga10b_cg_state st;

static uint32_t prod_readback(unsigned i)
{
    return ga10b_cg_writes[i].value & ~zero_bits_of(ga10b_cg_writes[i].offset);
}

/* A value per register that is never the prod one, nor PRI poison. */
static uint32_t reset_value(unsigned i)
{
    return (~ga10b_cg_writes[i].value ^ (i << 4)) & ~zero_bits_of(ga10b_cg_writes[i].offset);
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
        if (regs[ga10b_cg_writes[i].offset / 4u] != prod_readback(i)) return false;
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

    /* The chip's bits that read 0 are no difference. */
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
    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES - 1u && c.differ == 1u && c.unreadable == 0u);
    REQUIRE(c.listed == 1u && c.bad[0].offset == stuck_off &&
            c.bad[0].want == prod_readback(40) && c.bad[0].got == reset_value(40));

    /* Any one wrong bit of any register counts, whether or not the
     * register also has bits that read 0. */
    power_on();
    (void)ga10b_cg_enable(&ops, &st);
    for (unsigned i = 0; i < GA10B_CG_WRITES; i++) {
        uint32_t *r = &regs[ga10b_cg_writes[i].offset / 4u];
        for (unsigned b = 0; b < 32u; b++) {
            *r ^= 1u << b;
            ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
            if (c.differ != 1u || c.bad[0].offset != ga10b_cg_writes[i].offset) {
                fprintf(stderr, "FAIL 0x%06x bit %u wrong: %u differ\n",
                        (unsigned)ga10b_cg_writes[i].offset, b, (unsigned)c.differ);
                failures++;
            }
            *r ^= 1u << b;
        }
    }

    /* The list is bounded, the count is not. */
    unit_reset(GA10B_CG_SCOPE_ALL);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.differ == GA10B_CG_WRITES && c.listed == GA10B_CG_CHECK_LIST);
}

/* A register whose reset value could not be read is never written, not
 * even once it answers again, and is counted. */
static void test_unreadable_is_not_written(void)
{
    struct ga10b_cg_check c;
    power_on();
    const uint32_t off = ga10b_cg_writes[7].offset;
    poison_off = off;
    REQUIRE(ga10b_cg_enable(&ops, &st) == GA10B_CG_WRITES - 1u);
    REQUIRE(regs[off / 4u] == reset_value(7));
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES - 1u && c.differ == 0u && c.unreadable == 1u);

    poison_off = 0;
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_ALL) == GA10B_CG_WRITES - 1u);
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.differ == 0u && c.unreadable == 1u);
    REQUIRE(ga10b_cg_disable(&ops, &st) == GA10B_CG_WRITES - 1u);
    REQUIRE(all_reset());

    /* Readable when saved, poison later: written, counted. */
    power_on();
    (void)ga10b_cg_enable(&ops, &st);
    poison_off = off;
    ga10b_cg_verify(&ops, &st, GA10B_CG_SCOPE_ALL, &c);
    REQUIRE(c.match == GA10B_CG_WRITES - 1u && c.differ == 0u && c.unreadable == 1u);
}

static void test_reload_after_reset(void)
{
    /* Every register inside GR itself is in the GR scope. */
    unsigned gr = 0;
    for (unsigned g = 0; g < GA10B_CG_GROUPS; g++) {
        const struct ga10b_cg_group *grp = &ga10b_cg_groups[g];
        if (grp->scope == GA10B_CG_SCOPE_GR) gr += grp->count;
        for (unsigned i = grp->first; i < (unsigned)grp->first + grp->count; i++) {
            uint32_t off = ga10b_cg_writes[i].offset;
            if (off >= 0x400000u && off < 0x420000u) REQUIRE(grp->scope == GA10B_CG_SCOPE_GR);
        }
    }
    REQUIRE(gr == 132u);    /* nvgpu after a GR reset: trace lines 385-516 */

    power_on();
    (void)ga10b_cg_enable(&ops, &st);
    unit_reset(GA10B_CG_SCOPE_GSP);
    REQUIRE(!all_prod());
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_GSP) == 4u);
    REQUIRE(all_prod());

    (void)ga10b_cg_disable(&ops, &st);
    unit_reset(GA10B_CG_SCOPE_GSP);
    REQUIRE(ga10b_cg_reload(&ops, &st, GA10B_CG_SCOPE_GSP) == 0u);
    REQUIRE(all_reset());
}

/* ---- Recovery ---- */

struct fake_recovery {
    uint32_t resets;        /* scope the recovery resets; 0: level 1 */
    int rc;
    unsigned runs;
    bool ungated;           /* every clock ran when it started */
    unsigned wr_before;
};

static int fake_recover(void *arg)
{
    struct fake_recovery *f = arg;
    f->runs++;
    f->ungated = all_reset();
    f->wr_before = n_wr;
    unit_reset(f->resets);
    return f->rc;
}

static void test_recovery_runs_ungated(void)
{
    static const struct { const char *name; uint32_t resets; int rc; } cases[] = {
        { "level 1",                    0u,                 0 },
        { "level 1 failed",             0u,                 -10 },
        { "level 2",                    GA10B_CG_SCOPE_GR,  0 },
        { "level 2, preempt failed",    0u,                 -11 },
        { "level 2 failed after reset", GA10B_CG_SCOPE_GR,  -21 },
    };
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        const int before = failures;
        struct ga10b_cg_check c;
        unsigned written = 0;

        /* On: off first, then the recovery, then on. */
        struct fake_recovery f = { .resets = cases[k].resets, .rc = cases[k].rc };
        power_on();
        (void)ga10b_cg_enable(&ops, &st);
        n_wr = 0;
        REQUIRE(ga10b_cg_run_ungated(&ops, &st, fake_recover, &f, &written, &c) == cases[k].rc);
        REQUIRE(f.runs == 1u && f.ungated && f.wr_before == GA10B_CG_WRITES);
        REQUIRE(st.on && all_prod());
        REQUIRE(written == GA10B_CG_WRITES && n_wr == 2u * GA10B_CG_WRITES);
        REQUIRE(c.match == GA10B_CG_WRITES && c.differ == 0u);

        /* Switched off by hand: it stays off and nothing is written. */
        f = (struct fake_recovery){ .resets = cases[k].resets, .rc = cases[k].rc };
        (void)ga10b_cg_disable(&ops, &st);
        n_wr = 0;
        REQUIRE(ga10b_cg_run_ungated(&ops, &st, fake_recover, &f, &written, &c) == cases[k].rc);
        REQUIRE(f.runs == 1u && f.ungated && n_wr == 0u && written == 0u);
        REQUIRE(!st.on && all_reset() && c.differ == 0u);

        /* Never turned on since boot. */
        f = (struct fake_recovery){ .resets = cases[k].resets, .rc = cases[k].rc };
        power_on();
        REQUIRE(ga10b_cg_run_ungated(&ops, &st, fake_recover, &f, &written, &c) == cases[k].rc);
        REQUIRE(f.runs == 1u && n_wr == 0u && written == 0u && c.differ == 0u);

        if (failures != before) fprintf(stderr, "  in the recovery case \"%s\"\n", cases[k].name);
    }
}

int main(void)
{
    test_table_groups();
    test_table_offsets();
    test_zero_bits();
    test_table_against_trace(getenv("GA10B_NVGPU_TRACE"));
    test_enable_disable();
    test_read_back();
    test_unreadable_is_not_written();
    test_reload_after_reset();
    test_recovery_runs_ungated();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("All GA10B clock-gating tests passed\n");
    return 0;
}
