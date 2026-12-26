/*
 * test_pcie_tegra_cold.c — PCIe C8 cold bring-up sequence (#25) against
 * a mock of BPMP, MMIO, the vpcie3v3 GPIO and the GIC.
 *
 * The mock records every hook call in order, so the tests check the
 * properties the hardware needs: no C8 MMIO before BPMP has powered and
 * clocked the controller, vpcie3v3 and REFCLK before PERST# release,
 * DM_TYPE before the core reset release, the guarded entry points
 * refusing on an unpowered C8 without touching it, BARs inside the C8
 * MEM window where Linux puts them, and the evidence line formats of
 * docs/evidence/nic-25/tools/linux_regs.sh.
 *
 * Self-contained: one mock, one suite (test_suite_pcie_tegra_cold).
 */

#include "unity.h"
#include "test_harness.h"
#include "pcie_tegra194.h"
#include "pmm.h"
#include "kprintf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- mock ---------------------------------------------------------- */
#define M_APPL   0x140a0000UL
#define M_CFG    0x2a000000UL
#define M_ATU    0x2a040000UL
#define M_DBI    0x2a080000UL
#define M_GPIO   0x0c2f18a0UL         /* AON PAA.05 per-pin window */
#define M_BAR    0x3528000000ULL

enum ev_kind { EV_PG, EV_UPHY, EV_CLK, EV_APB, EV_CORE, EV_GPIO, EV_RD, EV_WR, EV_RATE };
struct ev { enum ev_kind k; uintptr_t a; uint32_t v; };

#define MAX_EV 4096
static struct ev g_ev[MAX_EV];
static int g_nev;
static bool m_bpmp_ok, m_pg_fail, m_link_never;
static bool m_perst_released;
static bool m_gpio_high;
static int m_dispatches;

#define MAX_REG 512
static uintptr_t m_addr[MAX_REG];
static uint32_t m_val[MAX_REG];
static int m_nreg;
/* EP BAR sizing state */
static bool m_bar_probe[6];

static void ev(enum ev_kind k, uintptr_t a, uint32_t v)
{
    if (g_nev < MAX_EV) {
        g_ev[g_nev++] = (struct ev){ k, a, v };
    }
}

static uint32_t *reg_slot(uintptr_t a)
{
    for (int i = 0; i < m_nreg; i++) {
        if (m_addr[i] == a) {
            return &m_val[i];
        }
    }
    if (m_nreg < MAX_REG) {
        m_addr[m_nreg] = a;
        m_val[m_nreg] = 0;
        return &m_val[m_nreg++];
    }
    return NULL;
}

static bool reg_get(uintptr_t a, uint32_t *v)
{
    for (int i = 0; i < m_nreg; i++) {
        if (m_addr[i] == a) {
            *v = m_val[i];
            return true;
        }
    }
    return false;
}

/* Endpoint config space (RTL8168-like). */
static uint32_t ep_cfg(uint32_t off)
{
    static const uint32_t bar_mask[6] = { 0xFFFFFF01u, 0, 0xFFFFF004u, 0xFFFFFFFFu,
                                          0xFFFFC004u, 0xFFFFFFFFu };
    if (off >= 0x10 && off < 0x28) {
        int b = (int)(off - 0x10) / 4;
        if (m_bar_probe[b]) {
            return bar_mask[b];
        }
        uint32_t v = 0;
        if (reg_get(M_CFG + off, &v)) {
            return v;
        }
        return b == 0 ? 1u : (b == 2 || b == 4) ? 4u : 0u;
    }
    uint32_t v = 0;
    switch (off) {
    case 0x00: return 0x816810ECu;
    case 0x34: return 0x70;
    case 0x70: return 0x0002B010u;                /* PCIe cap, next 0xB0 */
    case 0x74: return 0;
    case 0x92 & ~3u: return 0x10110000u;            /* LnkSta: SlotClk, Gen1 x1 */
    case 0x94: return 0x00000800u;                /* DevCap2: LTR */
    case 0xB0: return 0x00030011u;                /* MSI-X, 4 entries */
    case 0xB4: return 0x00000004u;                /* table BIR 4, offset 0 */
    default: break;
    }
    if (reg_get(M_CFG + off, &v)) {
        return v;
    }
    return 0;
}

static uint32_t dbi_val(uint32_t off)
{
    uint32_t v = 0;
    switch (off) {
    case 0x00: return 0x229C10DEu;
    case 0x34: return 0x70;
    case 0x70: return 0x00420010u;
    case 0x80: {                                  /* LnkCtl | LnkSta << 16 */
        uint32_t ctl = 0;
        (void)reg_get(M_DBI + 0x80, &ctl);
        uint32_t sta = 0x1000u;                   /* SlotClk */
        if (m_perst_released && !m_link_never) {
            sta |= 0x2011u;                       /* DLLLA, Gen1 x1 */
        }
        return (ctl & 0xFFFFu & ~0x20u) | (sta << 16);
    }
    case 0x94: return 0x00000800u;
    case 0x100: return 0;                         /* no ext caps */
    default: break;
    }
    if (reg_get(M_DBI + off, &v)) {
        return v;
    }
    return 0;
}

/* #25 C2: probe the endpoint-access bracket from inside enumeration
 * (every endpoint config read), and an endpoint that is not there. */
static bool m_probe_access, m_access_seen_open, m_no_ep;

static uint32_t m_read(uintptr_t a)
{
    if (a >= M_DBI && a < M_DBI + 0x40000) {
        return dbi_val((uint32_t)(a - M_DBI));
    }
    if (a >= M_CFG && a < M_CFG + 0x40000) {
        if (m_probe_access && tegra_pcie_c8_access_begin()) {
            m_access_seen_open = true;
            tegra_pcie_c8_access_end();
        }
        if (m_no_ep) {
            return 0xFFFFFFFFu;
        }
        /* The endpoint sits directly below the root port, so it answers
         * only Type 0 config requests (iATU region 0 type CFG0 = 4); a
         * Type 1 request (CFG1 = 5, the pre-#25 probe's bug) gets an
         * Unsupported Request and reads all-ones, as on hardware. */
        uint32_t ctrl1 = 0;
        (void)reg_get(M_ATU + 0x00, &ctrl1);
        if ((ctrl1 & 0x1Fu) != 0x4u) {
            return 0xFFFFFFFFu;
        }
        return ep_cfg((uint32_t)(a - M_CFG) & 0xFFFu);
    }
    if (a == M_APPL + 0xD0) {
        return m_perst_released && !m_link_never ? (0x11u << 3) : (0x03u << 3);
    }
    if (a == M_ATU + 0x04) {
        return 0x80000000u;                       /* region enabled */
    }
    uint32_t v = 0;
    (void)reg_get(a, &v);
    return v;
}

static void m_write(uintptr_t a, uint32_t v)
{
    if (a >= M_CFG + 0x10 && a < M_CFG + 0x28) {
        int b = (int)(a - M_CFG - 0x10) / 4;
        m_bar_probe[b] = (v == 0xFFFFFFFFu);
        if (m_bar_probe[b]) {
            return;
        }
    }
    if (a == M_APPL && (v & 1u)) {
        m_perst_released = true;
    } else if (a == M_APPL) {
        m_perst_released = false;
    }
    uint32_t *s = reg_slot(a);
    if (s != NULL) {
        *s = v;
    }
}

static bool o_bpmp_ready(void) { return m_bpmp_ok; }
static int o_pg_set(bool on) { ev(EV_PG, 0, on); return (on && m_pg_fail) ? 5 : 0; }
static int o_pg_get(int *on) { *on = 0; return 0; }
static int o_uphy_set(bool on) { ev(EV_UPHY, 0, on); return 0; }
static int o_clk_set(bool on) { ev(EV_CLK, 0, on); return 0; }
static int o_clk_is(int *on) { *on = 0; return 0; }
static int o_rate(uint64_t hz, uint64_t *got) { ev(EV_RATE, 0, 0); *got = hz; return 0; }
static int o_apb(bool as) { ev(EV_APB, 0, as); return 0; }
static int o_core(bool as) { ev(EV_CORE, 0, as); return 0; }
static int o_dt(struct tegra_pcie_c8_dt *dt)
{
    *dt = (struct tegra_pcie_c8_dt){ .found = true, .num_lanes = 2, .max_link_speed = 3,
                                     .vreg_found = true, .vreg_active_high = true,
                                     .vreg_gpio_base = M_GPIO, .vreg_gpio_pin = 5,
                                     .pci_domain = 8 };
    return 0;
}
static int o_gdrive(uintptr_t b, bool h) { ev(EV_GPIO, b, h); m_gpio_high = h; return 0; }
static int o_gread(uintptr_t b, struct tegra_pcie_c8_gpio_state *st)
{
    (void)b;
    *st = (struct tegra_pcie_c8_gpio_state){ .valid = true, .enable_config = 1,
                                             .output_control = 1, .output_value = 0 };
    return 0;
}
static uint32_t o_rd32(uintptr_t a) { ev(EV_RD, a, 0); return m_read(a); }
static void o_wr32(uintptr_t a, uint32_t v)
{
    ev(EV_WR, a, v);
    m_write(a, v);
    if (a == M_BAR + 0x4000 + 0x48) {                 /* RTL TCTR restart */
        m_dispatches++;
        tegra_pcie_c8_msi_dispatch(1u);
    }
}
static uint16_t o_rd16(uintptr_t a)
{
    ev(EV_RD, a, 0);
    uint32_t w = m_read(a & ~(uintptr_t)3);
    return (uint16_t)(w >> (8 * (a & 2)));
}
static void o_wr16(uintptr_t a, uint16_t v)
{
    ev(EV_WR, a, v);
    uintptr_t base = a & ~(uintptr_t)3;
    uint32_t w = 0;
    if (base >= M_CFG && base < M_CFG + 0x1000) {
        (void)reg_get(base, &w);
    } else {
        (void)reg_get(base, &w);
    }
    unsigned sh = 8u * (unsigned)(a & 2);
    w = (w & ~(0xFFFFu << sh)) | ((uint32_t)v << sh);
    uint32_t *s = reg_slot(base);
    if (s != NULL) {
        *s = w;
    }
}
static uint8_t o_rd8(uintptr_t a) { ev(EV_RD, a, 0); return (uint8_t)(m_read(a & ~(uintptr_t)3) >> (8 * (a & 3))); }
static void o_wr8(uintptr_t a, uint8_t v)
{
    ev(EV_WR, a, v);
    (void)a;
    (void)v;
}
/* #25 C2: optional hook, so a test can end an endpoint access while
 * power-off is waiting for it (another CPU leaving its BAR access). */
static void (*m_udelay_hook)(void);
static void o_udelay(uint32_t us)
{
    (void)us;
    if (m_udelay_hook != NULL) {
        m_udelay_hook();
    }
}
static uint64_t g_now;
static uint64_t o_now(void) { g_now += 10; return g_now; }
static uint64_t o_counter(void) { return g_now; }
static uint64_t o_counter_hz(void) { return 1000000u; }
static int o_irq_attach(void) { return 0; }
static int o_intr_attach(void) { return 0; }
static void o_intr_disable(void) { }
static uint32_t o_msi(void) { return 0x80123440u; }

static const struct tegra_pcie_c8_ops mock_ops = {
    .bpmp_ready = o_bpmp_ready, .pg_set = o_pg_set, .pg_get = o_pg_get,
    .uphy_set = o_uphy_set, .clk_set = o_clk_set, .clk_is_enabled = o_clk_is,
    .clk_set_rate = o_rate, .rst_apb = o_apb, .rst_core = o_core,
    .dt_read = o_dt, .gpio_drive = o_gdrive, .gpio_read = o_gread,
    .rd32 = o_rd32, .wr32 = o_wr32, .rd16 = o_rd16, .wr16 = o_wr16,
    .rd8 = o_rd8, .wr8 = o_wr8, .udelay = o_udelay, .now_us = o_now,
    .counter = o_counter, .counter_hz = o_counter_hz, .irq_attach = o_irq_attach,
    .intr_attach = o_intr_attach, .intr_disable = o_intr_disable, .msi_target = o_msi,
};

static void mock_reset(void)
{
    m_bpmp_ok = true;
    (void)tegra_pcie_c8_power_off_ops(&mock_ops, false);   /* clear driver state */
    g_nev = 0;
    m_nreg = 0;
    m_pg_fail = m_link_never = m_perst_released = m_gpio_high = false;
    m_dispatches = 0;
    for (int i = 0; i < 6; i++) {
        m_bar_probe[i] = false;
    }
}

static bool is_c8_mmio(const struct ev *e)
{
    if (e->k != EV_RD && e->k != EV_WR) {
        return false;
    }
    return (e->a >= M_APPL && e->a < M_APPL + 0x20000) ||
           (e->a >= M_CFG && e->a < M_DBI + 0x40000) ||
           (e->a >= 0x03f40000UL && e->a < 0x03f60000UL) ||
           (e->a >= M_BAR && e->a < M_BAR + 0x08000000ULL);
}

static int first_index(bool (*pred)(const struct ev *))
{
    for (int i = 0; i < g_nev; i++) {
        if (pred(&g_ev[i])) {
            return i;
        }
    }
    return -1;
}

static bool is_apb_release(const struct ev *e) { return e->k == EV_APB && e->v == 0; }
static bool is_core_release(const struct ev *e) { return e->k == EV_CORE && e->v == 0; }
static bool is_clk_on(const struct ev *e) { return e->k == EV_CLK && e->v == 1; }
static bool is_pg_on(const struct ev *e) { return e->k == EV_PG && e->v == 1; }
static bool is_supply_on(const struct ev *e) { return e->k == EV_GPIO && e->v == 1; }
static bool is_perst_release(const struct ev *e)
{
    return e->k == EV_WR && e->a == M_APPL && (e->v & 1u);
}
static bool is_dm_type(const struct ev *e) { return e->k == EV_WR && e->a == M_APPL + 0x100; }
static bool is_dbi_access(const struct ev *e)
{
    return (e->k == EV_RD || e->k == EV_WR) && e->a >= M_CFG && e->a < M_DBI + 0x40000;
}

/* ---- tests ---------------------------------------------------------- */

static void test_c8_cold_run_reaches_l0_and_enumerates(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    int rc = tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, rc);
    TEST_ASSERT_EQUAL_INT(C8_STEP_DONE, r.step);
    TEST_ASSERT_TRUE(tegra_pcie_c8_is_powered());
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
    TEST_ASSERT_EQUAL_HEX32(0x11, r.ltssm);
    TEST_ASSERT_EQUAL_HEX32(0x229C10DEu, r.rc_id);
    TEST_ASSERT_EQUAL_HEX32(0x816810ECu, r.ep_id);
    /* Linux: BAR4 16 KB at 0x35_2800_0000, BAR2 4 KB at 0x35_2800_4000,
     * I/O BAR0 at 0x2a10_1000. */
    TEST_ASSERT_EQUAL_UINT64(0x3528000000ULL, r.bar_cpu[4]);
    TEST_ASSERT_EQUAL_UINT64(0x4000u, r.bar_size[4]);
    TEST_ASSERT_EQUAL_UINT64(0x3528004000ULL, r.bar_cpu[2]);
    TEST_ASSERT_EQUAL_UINT64(0x1000u, r.bar_size[2]);
    /* I/O BAR left unassigned, I/O decode off on both ends. */
    TEST_ASSERT_EQUAL_UINT64(0, r.bar_cpu[0]);
    TEST_ASSERT_TRUE(r.bar_is_io[0]);
    /* Bridge MEM window 0x4000_0000..0x400F_FFFF, as Linux. */
    uint32_t w = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0x20, &w));
    TEST_ASSERT_EQUAL_HEX32(0x40004000u, w);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_EP_CFG, 0x18, &w));
    TEST_ASSERT_EQUAL_HEX32(0x40004004u, w);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_EP_CFG, 0x20, &w));
    TEST_ASSERT_EQUAL_HEX32(0x40000004u, w);
    /* MSI-X self-test delivered through the dispatch path. */
    TEST_ASSERT_EQUAL_INT(1 + 500, m_dispatches);     /* first + burst */
    TEST_ASSERT_EQUAL_UINT32(500, r.irq_burst_n);
    TEST_ASSERT_EQUAL_UINT32(500, r.irq_burst_ok);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, r.irq_rc);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0x04, &w));
    TEST_ASSERT_EQUAL_HEX32(0, w & 0x1u);             /* RC I/O decode off */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0x1C, &w));
    TEST_ASSERT_EQUAL_HEX32(0x00F0u, w & 0xFFFFu);    /* I/O window closed */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0x82C + 0xC, &w));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, w);          /* MSI group 1 masked */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0x12C, &w));
    TEST_ASSERT_EQUAL_HEX32(0, w);                    /* mock has no AER cap: untouched */
    TEST_ASSERT_TRUE(r.irq_count >= 1);
    TEST_ASSERT_EQUAL_HEX32(0x80123440u, r.msi_addr);
    /* MSI-X table entry 0 points at the iMSI-RX address. */
    TEST_ASSERT_TRUE(reg_get(M_BAR + 0, &w));
    TEST_ASSERT_EQUAL_HEX32(0x80123440u, w);
}

static void test_c8_no_mmio_before_power_and_clock(void)
{
    mock_reset();
    (void)tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL);
    int mmio = first_index(is_c8_mmio);
    int pg = first_index(is_pg_on), clk = first_index(is_clk_on);
    int apb = first_index(is_apb_release), core = first_index(is_core_release);
    int dbi = first_index(is_dbi_access);
    TEST_ASSERT_TRUE(pg >= 0 && clk > pg && apb > clk);
    TEST_ASSERT_TRUE(mmio > apb);
    TEST_ASSERT_TRUE(dbi > core);
}

static void test_c8_supply_and_refclk_before_perst_release(void)
{
    mock_reset();
    (void)tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL);
    int supply = first_index(is_supply_on);
    int perst = first_index(is_perst_release);
    TEST_ASSERT_TRUE(supply >= 0);
    TEST_ASSERT_TRUE(perst > supply);
    /* Every APPL_PINMUX write from the REFCLK clear on has bits 4/5 clear,
     * and the first one with bit 0 set (PERST# release) comes after it. */
    int clear = -1;
    for (int i = 0; i < g_nev; i++) {
        if (g_ev[i].k == EV_WR && g_ev[i].a == M_APPL && !(g_ev[i].v & 0x30u)) {
            clear = i;
            break;
        }
    }
    TEST_ASSERT_TRUE(clear >= 0 && clear < perst);
    for (int i = clear; i < g_nev; i++) {
        if (g_ev[i].k == EV_WR && g_ev[i].a == M_APPL) {
            TEST_ASSERT_EQUAL_HEX32(0, g_ev[i].v & 0x30u);
        }
    }
}

static void test_c8_refclk_bits_cleared_from_edk2_state(void)
{
    mock_reset();
    /* edk2 teardown value: CLKREQ_OVERRIDE{,_EN}, CLK_OUTPUT_IN_OVERRIDE_EN. */
    *reg_slot(M_APPL) = 0x0000181Cu;
    struct tegra_pcie_c8_result r;
    (void)tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r);
    TEST_ASSERT_EQUAL_HEX32(0x0000181Cu, r.pinmux_before);
    /* CLKREQ override on, value 0; REFCLK override off: 0x1804. */
    TEST_ASSERT_EQUAL_HEX32(0x00001804u, r.pinmux_after);
    uint32_t pm = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_APPL, 0, &pm));
    TEST_ASSERT_EQUAL_HEX32(0x00001805u, pm);     /* Linux's running value */
}

static void test_c8_dm_type_before_core_reset_release(void)
{
    mock_reset();
    (void)tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL);
    int dm = first_index(is_dm_type);
    int core = first_index(is_core_release);
    TEST_ASSERT_TRUE(dm >= 0 && core > dm);
}

static void test_c8_bpmp_down_touches_nothing(void)
{
    mock_reset();
    m_bpmp_ok = false;
    struct tegra_pcie_c8_result r;
    int rc = tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_BPMP, rc);
    TEST_ASSERT_EQUAL_INT(C8_STEP_BPMP, r.step);
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_c8_mmio));
    TEST_ASSERT_FALSE(tegra_pcie_c8_is_powered());
}

static void test_c8_pg_failure_touches_nothing(void)
{
    mock_reset();
    m_pg_fail = true;
    struct tegra_pcie_c8_result r;
    int rc = tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_BPMP, rc);
    TEST_ASSERT_EQUAL_INT(C8_STEP_PG, r.step);
    TEST_ASSERT_EQUAL_INT(5, r.bpmp_rc);
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_c8_mmio));
    TEST_ASSERT_FALSE(tegra_pcie_c8_is_powered());
}

static void test_c8_link_timeout_keeps_power_refuses_endpoint(void)
{
    mock_reset();
    m_link_never = true;
    struct tegra_pcie_c8_result r;
    int rc = tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_LINK, rc);
    TEST_ASSERT_EQUAL_INT(C8_STEP_LINK, r.step);
    TEST_ASSERT_EQUAL_HEX32(0x03, r.ltssm);
    TEST_ASSERT_TRUE(tegra_pcie_c8_is_powered());   /* dumps still possible */
    TEST_ASSERT_FALSE(tegra_pcie_c8_link_is_up());
    uint32_t v = 0;
    int before = g_nev;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NO_LINK, tegra_pcie_c8_read32(C8_REGION_EP_CFG, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NO_LINK, pcie_tegra_probe_endpoint(&v));
    TEST_ASSERT_EQUAL_INT(before, g_nev);
}

static int g_lines;
static char g_last_line[128];
static void count_emit(void *ctx, const char *line)
{
    (void)ctx;
    g_lines++;
    size_t i = 0;
    for (; line[i] != '\0' && i + 1 < sizeof(g_last_line); i++) {
        g_last_line[i] = line[i];
    }
    g_last_line[i] = '\0';
}

static void test_c8_guarded_entry_points_refuse_when_unpowered(void)
{
    mock_reset();
    TEST_ASSERT_FALSE(tegra_pcie_c8_is_powered());
    uint32_t v = 0;
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, tegra_pcie_c8_read32(C8_REGION_APPL, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, tegra_pcie_c8_read32(C8_REGION_DBI, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, tegra_pcie_c8_read32(C8_REGION_EP_CFG, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, pcie_tegra_probe_endpoint(&v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, pcie_tegra_start_link(10, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_dump_appl_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_dump_dbi_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_dump_iatu_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_dump_cfg_ops(&mock_ops, true, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_msi_set_handler(0, NULL, NULL));
    struct pcie_tegra_snapshot s;
    pcie_tegra_read_snapshot(&s);
    TEST_ASSERT_FALSE(s.powered);
    TEST_ASSERT_EQUAL_INT(0, g_lines);
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_c8_mmio));
}

static void test_c8_rerun_while_powered_is_refused(void)
{
    mock_reset();
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL));
    g_nev = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_ALREADY, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_nev);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_power_off_ops(&mock_ops, true));
    TEST_ASSERT_FALSE(tegra_pcie_c8_is_powered());
    TEST_ASSERT_FALSE(m_gpio_high);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL));
}

static void test_c8_novreg_leaves_supply_alone(void)
{
    mock_reset();
    struct tegra_pcie_c8_cfg c = tegra_pcie_c8_default_cfg();
    c.enable_vpcie3v3 = false;
    struct tegra_pcie_c8_result r;
    (void)tegra_pcie_c8_cold_run_ops(&mock_ops, &c, &r);
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_supply_on));
    TEST_ASSERT_FALSE(r.supply_driven);
}

static void test_c8_boot_hook_decision(void)
{
    mock_reset();
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_C8_HOOK_SKIPPED,
                          tegra_pcie_c8_boot_hook_ops(&mock_ops, -1, true));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_C8_HOOK_SKIPPED,
                          tegra_pcie_c8_boot_hook_ops(&mock_ops, 0, false));
    TEST_ASSERT_EQUAL_INT(0, g_nev);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_boot_hook_ops(&mock_ops, 0, true));
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
}

static void test_c8_dump_formats_match_linux_capture(void)
{
    char buf[96];
    tegra_pcie_c8_format_reg(buf, sizeof(buf), "APPL_PINMUX", 0x140a0000u, 0x1805u);
    TEST_ASSERT_EQUAL_STRING("APPL_PINMUX                          0x140a0000 0x00001805", buf);
    tegra_pcie_c8_format_reg(buf, sizeof(buf), "DBI_HDR_000", 0x2a080000u, 0x229C10DEu);
    TEST_ASSERT_EQUAL_STRING("DBI_HDR_000                          0x2a080000 0x229C10DE", buf);

    mock_reset();
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, NULL));
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_appl_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(36, g_lines);           /* linux_regs.sh APPL list */
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_dbi_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(64 + 15 + 16, g_lines);
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_iatu_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(80, g_lines);
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_cfg_ops(&mock_ops, true, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(256, g_lines);
    TEST_ASSERT_EQUAL_STRING("ff0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00", g_last_line);
}

static void test_c8_dt_supplies_layout(void)
{
    struct tegra_pcie_c8_dt dt = { .found = true, .vddio_pex_ctl_phandle = 0xf5,
        .vpcie3v3_phandle = 0x10e, .num_lanes = 2, .max_link_speed = 3, .pci_domain = 8,
        .vreg_found = true, .vreg_min_uv = 3300000, .vreg_max_uv = 3300000,
        .vreg_gpio_phandle = 0x105, .vreg_gpio_pin = 5, .vreg_active_high = true,
        .vreg_gpio_base = M_GPIO, .vreg_gpio_line = 5 };
    const char *nm = "regulator-vdd-3v3-pcie", *rn = "VDD_3V3_PCIE", *lb = "PAA.05";
    for (int i = 0; nm[i]; i++) { dt.vreg_node[i] = nm[i]; }
    for (int i = 0; rn[i]; i++) { dt.vreg_name[i] = rn[i]; }
    for (int i = 0; lb[i]; i++) { dt.vreg_gpio_label[i] = lb[i]; }
    struct tegra_pcie_c8_gpio_state g = { .valid = true, .enable_config = 3,
                                          .output_control = 0, .output_value = 1, .input = 1 };
    g_lines = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_dt_supplies(&dt, &g, count_emit, NULL));
    TEST_ASSERT_EQUAL_STRING(" gpio-5   (PAA.05              |regulator-vdd-3v3-pc) out hi ",
                             g_last_line);
}

/* #25 C1: bus 1 holds the endpoint itself, so its config requests are
 * Type 0 (iATU region 0 type CFG0); the old probe used Type 1 (CFG1) and
 * every endpoint read came back all-ones. */
static void test_c8_bus1_config_requests_are_type0(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    uint32_t ctrl1 = 0xFFu;
    TEST_ASSERT_TRUE(reg_get(M_ATU + 0x00, &ctrl1));
    TEST_ASSERT_EQUAL_HEX32(0x4u, ctrl1 & 0x1Fu);
    TEST_ASSERT_EQUAL_HEX32(0x816810ECu, r.ep_id);
}

/* The iMSI-RX target page is a whole page of the kernel image, below the
 * PMM heap, and the allocator never returns it. */
static void test_c8_msi_page_reserved_from_pmm(void)
{
    uintptr_t page = (uintptr_t)tegra_pcie_c8_msi_page();
    TEST_ASSERT_EQUAL_UINT64(0, page & 0xFFFu);
    struct pmm_stats st;
    pmm_get_stats(&st);
    TEST_ASSERT_TRUE(page + 4096u <= st.heap_start);
    enum { N = 256 };
    static void *got[N];
    int n = 0;
    for (; n < N; n++) {
        got[n] = pmm_alloc_page();
        if (got[n] == NULL) {
            break;
        }
        TEST_ASSERT_TRUE((uintptr_t)got[n] != page);
        TEST_ASSERT_TRUE((uintptr_t)got[n] >= st.heap_start);
    }
    for (int i = 0; i < n; i++) {
        pmm_free_page(got[i]);
    }
    TEST_ASSERT_TRUE(n > 0);
}

/* ---- #25 C2: endpoint access users ---- */
static int m_hook_calls, m_end_at_ev;

static void end_access_after_5(void)
{
    if (++m_hook_calls == 5) {
        m_end_at_ev = g_nev;
        tegra_pcie_c8_access_end();
    }
}

static bool is_perst_assert(const struct ev *e)
{
    return e->k == EV_WR && e->a == M_APPL && (e->v & 1u) == 0;   /* APPL_PINMUX */
}

static void test_c8_power_off_waits_for_endpoint_access(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    uint32_t gen = tegra_pcie_c8_generation();
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(1, tegra_pcie_c8_access_users());
    uint32_t timeouts = tegra_pcie_c8_access_drain_timeouts();
    g_nev = 0;
    m_hook_calls = 0;
    m_end_at_ev = -1;
    m_udelay_hook = end_access_after_5;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    m_udelay_hook = NULL;
    /* The user left first; no C8 register was touched before that. */
    TEST_ASSERT_TRUE(m_end_at_ev >= 0);
    int perst = first_index(is_perst_assert);
    TEST_ASSERT_TRUE(perst >= m_end_at_ev);
    for (int i = 0; i < m_end_at_ev; i++) {
        TEST_ASSERT_FALSE(is_c8_mmio(&g_ev[i]));
    }
    TEST_ASSERT_EQUAL_UINT32(timeouts, tegra_pcie_c8_access_drain_timeouts());
    /* After power-off nothing may start an access. */
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    /* A new link-up is a new generation. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    TEST_ASSERT_EQUAL_UINT32(gen + 1u, tegra_pcie_c8_generation());
}

static void test_c8_power_off_drain_timeout_refuses(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    uint32_t timeouts = tegra_pcie_c8_access_drain_timeouts();
    g_nev = 0;
    /* A user that never leaves: power-off refuses and tears nothing down. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_BUSY, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    TEST_ASSERT_EQUAL_UINT32(timeouts + 1u, tegra_pcie_c8_access_drain_timeouts());
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_perst_assert));
    TEST_ASSERT_FALSE(tegra_pcie_c8_endpoint_quiesced());   /* never torn down */
    for (int i = 0; i < g_nev; i++) {
        TEST_ASSERT_FALSE(g_ev[i].k == EV_CLK || g_ev[i].k == EV_PG || g_ev[i].k == EV_UPHY);
    }
    TEST_ASSERT_TRUE(tegra_pcie_c8_is_powered());
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
    tegra_pcie_c8_access_end();
    /* The endpoint is still usable, and power-off now goes through. */
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    tegra_pcie_c8_access_end();
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
}

static void test_c8_access_refused_until_enumerated(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    /* During enumeration (after L0) the bracket must refuse. */
    m_probe_access = true;
    m_access_seen_open = false;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    m_probe_access = false;
    TEST_ASSERT_FALSE(m_access_seen_open);
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    tegra_pcie_c8_access_end();
    /* A retrain (pcietrain's start_link) reaches L0 but leaves the
     * endpoint unusable, and is not a new generation. */
    uint32_t gen = tegra_pcie_c8_generation();
    uint32_t ltssm = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, pcie_tegra_start_link(100, &ltssm));
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(gen, tegra_pcie_c8_generation());
}

/* #1875: `c8 off` on another CPU completes after pcietrain entered
 * start_link and before start_link owns the transition. */
static int m_off_rc;

static void power_off_before_start_link(void)
{
    m_off_rc = tegra_pcie_c8_power_off_ops(&mock_ops, false);
    g_nev = 0;
}

static void test_c8_start_link_after_concurrent_power_off(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    uint32_t ltssm = 0;
    m_off_rc = -1;
    tegra_pcie_c8_test_start_link_hook(power_off_before_start_link);
    int rc = pcie_tegra_start_link(100, &ltssm);
    tegra_pcie_c8_test_start_link_hook(NULL);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, m_off_rc);
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, rc);
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_c8_mmio));
    TEST_ASSERT_FALSE(tegra_pcie_c8_link_is_up());
    /* The refusal gave the transition lock back. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
}

static void test_c8_noenum_run_leaves_endpoint_unusable(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    uint32_t gen = tegra_pcie_c8_generation();
    struct tegra_pcie_c8_cfg c = tegra_pcie_c8_default_cfg();
    c.enumerate = false;                         /* `c8 up noenum` */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, &c, &r));
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(gen, tegra_pcie_c8_generation());
    TEST_ASSERT_FALSE(tegra_pcie_c8_endpoint_quiesced());
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    TEST_ASSERT_TRUE(tegra_pcie_c8_endpoint_quiesced());
    c = tegra_pcie_c8_default_cfg();
    c.irq_test = false;                          /* `c8 up noirq` */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, &c, &r));
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(gen, tegra_pcie_c8_generation());
}

static void test_c8_access_refused_after_failed_enumeration(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    uint32_t gen = tegra_pcie_c8_generation();
    m_no_ep = true;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NO_DEVICE, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    m_no_ep = false;
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_EQUAL_UINT32(gen, tegra_pcie_c8_generation());
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
}

/* slmos-review W1: root-port diagnostics (dumps, snapshot, read32)
 * hold a powered-only bracket that power-off drains, they need no
 * enumerated endpoint, and they leave no user behind. */
static void test_c8_diag_reads_hold_powered_bracket(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    struct tegra_pcie_c8_cfg c = tegra_pcie_c8_default_cfg();
    c.enumerate = false;                         /* powered, not usable */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, &c, &r));
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());
    TEST_ASSERT_TRUE(tegra_pcie_c8_powered_begin());
    TEST_ASSERT_EQUAL_UINT32(1, tegra_pcie_c8_access_users());
    /* A diagnostic still inside: power-off refuses, tears nothing down. */
    g_nev = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_BUSY, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    TEST_ASSERT_EQUAL_INT(-1, first_index(is_perst_assert));
    TEST_ASSERT_TRUE(tegra_pcie_c8_is_powered());
    tegra_pcie_c8_access_end();
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    /* Every diagnostic entry point balances its bracket. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_appl_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_dbi_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_iatu_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_cfg_ops(&mock_ops, false, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_dump_cfg_ops(&mock_ops, true, count_emit, NULL));
    struct pcie_tegra_snapshot s;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, pcie_tegra_read_snapshot(&s));
    TEST_ASSERT_TRUE(s.powered);
    uint32_t v = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_read32(C8_REGION_DBI, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_ARG, tegra_pcie_c8_read32(C8_REGION_DBI, 0x1000u, &v));
    tegra_pcie_c8_intr_dispatch();
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    /* msi_set_handler takes its own bracket, alone or nested in a caller's. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_msi_set_handler(0, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    TEST_ASSERT_TRUE(tegra_pcie_c8_powered_begin());
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_msi_set_handler(0, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(1, tegra_pcie_c8_access_users());
    tegra_pcie_c8_access_end();
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    /* With no diagnostic inside, power-off goes through, and the
     * diagnostics then refuse without a register access. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_power_off_ops(&mock_ops, false));
    TEST_ASSERT_FALSE(tegra_pcie_c8_powered_begin());
    g_nev = 0;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_dump_dbi_ops(&mock_ops, count_emit, NULL));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, pcie_tegra_read_snapshot(&s));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED, tegra_pcie_c8_read32(C8_REGION_DBI, 0, &v));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_ERR_NOT_POWERED,
                          tegra_pcie_c8_msi_set_handler(0, NULL, NULL));
    for (int i = 0; i < g_nev; i++) {
        TEST_ASSERT_FALSE(is_c8_mmio(&g_ev[i]));
    }
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
}

/* #1347: what the suite does around its cases, on a mock C8 that is
 * up and enumerated, with an endpoint handler registered: save, a mock
 * reset (what every case starts with), restore. The endpoint is usable
 * again, on the same generation, with the same handler, and a second
 * restore of the same slot is refused. */
static int g_restore_hits;
static void restore_handler(void *arg)
{
    (void)arg;
    g_restore_hits++;
}

static void test_c8_state_restore_hooks(void)
{
    mock_reset();
    struct tegra_pcie_c8_result r;
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_cold_run_ops(&mock_ops, NULL, &r));
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_msi_set_handler(3, restore_handler, NULL));
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    tegra_pcie_c8_access_end();
    uint32_t gen = tegra_pcie_c8_generation();

    tegra_pcie_c8_test_save(1);
    /* A case that clears the vector, as test_c8_diag_reads_hold_powered_bracket does. */
    TEST_ASSERT_EQUAL_INT(TEGRA_PCIE_OK, tegra_pcie_c8_msi_set_handler(3, NULL, NULL));
    mock_reset();
    TEST_ASSERT_FALSE(tegra_pcie_c8_is_powered());
    TEST_ASSERT_FALSE(tegra_pcie_c8_access_begin());   /* the #1347 refusal */
    TEST_ASSERT_TRUE(tegra_pcie_c8_endpoint_quiesced());

    TEST_ASSERT_TRUE(tegra_pcie_c8_test_restore(1));
    TEST_ASSERT_TRUE(tegra_pcie_c8_is_powered());
    TEST_ASSERT_TRUE(tegra_pcie_c8_link_is_up());
    TEST_ASSERT_TRUE(tegra_pcie_c8_access_begin());
    tegra_pcie_c8_access_end();
    TEST_ASSERT_FALSE(tegra_pcie_c8_endpoint_quiesced());
    TEST_ASSERT_EQUAL_UINT32(gen, tegra_pcie_c8_generation());
    TEST_ASSERT_EQUAL_UINT32(0, tegra_pcie_c8_access_users());
    g_restore_hits = 0;
    tegra_pcie_c8_msi_dispatch(1u << 3);
    TEST_ASSERT_EQUAL_INT(1, g_restore_hits);
    TEST_ASSERT_FALSE(tegra_pcie_c8_test_restore(1));
    TEST_ASSERT_FALSE(tegra_pcie_c8_test_restore(-1));
    mock_reset();
}

int test_suite_pcie_tegra_cold(void)
{
    /* #1347: on Jetson the real C8 is up and the RTL8168 sits on it.
     * Every case resets this driver through mock ops, which clears its
     * software state; save it first, put it back at the end. */
    tegra_pcie_c8_test_save(0);
    UNITY_BEGIN();
    RUN_TEST(test_c8_cold_run_reaches_l0_and_enumerates);
    RUN_TEST(test_c8_no_mmio_before_power_and_clock);
    RUN_TEST(test_c8_supply_and_refclk_before_perst_release);
    RUN_TEST(test_c8_refclk_bits_cleared_from_edk2_state);
    RUN_TEST(test_c8_dm_type_before_core_reset_release);
    RUN_TEST(test_c8_bpmp_down_touches_nothing);
    RUN_TEST(test_c8_pg_failure_touches_nothing);
    RUN_TEST(test_c8_link_timeout_keeps_power_refuses_endpoint);
    RUN_TEST(test_c8_guarded_entry_points_refuse_when_unpowered);
    RUN_TEST(test_c8_rerun_while_powered_is_refused);
    RUN_TEST(test_c8_novreg_leaves_supply_alone);
    RUN_TEST(test_c8_boot_hook_decision);
    RUN_TEST(test_c8_dump_formats_match_linux_capture);
    RUN_TEST(test_c8_dt_supplies_layout);
    RUN_TEST(test_c8_bus1_config_requests_are_type0);
    RUN_TEST(test_c8_msi_page_reserved_from_pmm);
    RUN_TEST(test_c8_power_off_waits_for_endpoint_access);
    RUN_TEST(test_c8_power_off_drain_timeout_refuses);
    RUN_TEST(test_c8_access_refused_until_enumerated);
    RUN_TEST(test_c8_start_link_after_concurrent_power_off);
    RUN_TEST(test_c8_access_refused_after_failed_enumeration);
    RUN_TEST(test_c8_noenum_run_leaves_endpoint_unusable);
    RUN_TEST(test_c8_diag_reads_hold_powered_bracket);
    RUN_TEST(test_c8_state_restore_hooks);
    /* Leave the driver state as the boot found it: off through the
     * mocks (what QEMU and a no-C8 boot had), then the saved state put
     * back, so a real powered C8 is powered, linked and ready again. */
    m_bpmp_ok = true;
    (void)tegra_pcie_c8_power_off_ops(&mock_ops, false);
    int failures = UNITY_END();
    if (!tegra_pcie_c8_test_restore(0)) {
        uart_printf("[FAIL] pcie_tegra_cold: C8 driver state was not restored (#1347)\n");
        failures++;
    }
    return failures;
}
