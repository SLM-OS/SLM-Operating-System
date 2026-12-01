/*
 * pcie_tegra194.c — real hardware ops for the Tegra234 PCIe C8 cold
 * bring-up (#25).
 *
 * The sequence itself lives in pcie_tegra234_c8_cold.c and reaches the
 * hardware only through tegra_pcie_c8_real_ops, defined here: BPMP
 * (power domain, UPHY, clock, resets), raw MMIO with the DSB convention
 * of uart_tegra.c, the AON GPIO that switches VDD_3V3_PCIE, the GIC
 * handler for the DesignWare iMSI-RX SPI, and the firmware DTB.
 *
 * Off Jetson every hook refuses (bpmp_ready() is false), so a cold run
 * stops at its first step without touching anything.
 */

#include "pcie_tegra194.h"

#include <stdbool.h>
#include <stdint.h>

#include "platform.h"

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include "bpmp.h"
#include "debug.h"
#include "dtb.h"
#include "gic.h"
#include "timer.h"

/* SPI 356 = "intr", SPI 357 = "msi" of pcie@140a0000 (tegra234.dtsi). */
#define C8_INTR_SPI         356u
#define C8_INTR_INTID       (C8_INTR_SPI + GIC_SPI_START)
#define C8_MSI_SPI          357u
#define C8_MSI_INTID        (C8_MSI_SPI + GIC_SPI_START)
#define C8_DBI_MSI_STATUS   (TEGRA_PCIE_C8_DBI_BASE + 0x830u)
#define C8_CID              8u

/* AON GPIO per-pin window (gpio_tegra.h layout). */
#define GPIO_ENABLE_CONFIG  0x00u
#define GPIO_INPUT          0x08u
#define GPIO_OUTPUT_CONTROL 0x0Cu
#define GPIO_OUTPUT_VALUE   0x10u

static inline uint32_t mmio_rd32(uintptr_t a)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return *(volatile uint32_t *)a;
}
static inline void mmio_wr32(uintptr_t a, uint32_t v)
{
    *(volatile uint32_t *)a = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static uint32_t op_rd32(uintptr_t a) { return mmio_rd32(a); }
static void op_wr32(uintptr_t a, uint32_t v) { mmio_wr32(a, v); }
static uint16_t op_rd16(uintptr_t a)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return *(volatile uint16_t *)a;
}
static void op_wr16(uintptr_t a, uint16_t v)
{
    *(volatile uint16_t *)a = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static uint8_t op_rd8(uintptr_t a)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return *(volatile uint8_t *)a;
}
static void op_wr8(uintptr_t a, uint8_t v)
{
    *(volatile uint8_t *)a = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool op_bpmp_ready(void) { return bpmp_is_available(); }
static int op_pg_set(bool on) { return bpmp_pg_set_state(TEGRA234_POWER_DOMAIN_PCIEX4CA, on); }
static int op_pg_get(int *on) { return bpmp_pg_get_state(TEGRA234_POWER_DOMAIN_PCIEX4CA, on); }
static int op_uphy_set(bool on) { return bpmp_uphy_pcie_controller_state(C8_CID, on); }
static int op_clk_set(bool on)
{
    return on ? bpmp_clk_enable(TEGRA234_CLK_PEX2_C8_CORE)
              : bpmp_clk_disable(TEGRA234_CLK_PEX2_C8_CORE);
}
static int op_clk_is_enabled(int *on) { return bpmp_clk_is_enabled(TEGRA234_CLK_PEX2_C8_CORE, on); }
static int op_clk_set_rate(uint64_t hz, uint64_t *got)
{
    return bpmp_clk_set_rate(TEGRA234_CLK_PEX2_C8_CORE, hz, got);
}
static int op_rst_apb(bool assert)
{
    return assert ? bpmp_reset_assert(TEGRA234_RESET_PEX2_CORE_8_APB)
                  : bpmp_reset_deassert(TEGRA234_RESET_PEX2_CORE_8_APB);
}
static int op_rst_core(bool assert)
{
    return assert ? bpmp_reset_assert(TEGRA234_RESET_PEX2_CORE_8)
                  : bpmp_reset_deassert(TEGRA234_RESET_PEX2_CORE_8);
}

/* The firmware DTB does not change after boot: parse once. */
static int g_dt_rc = 1;
static struct tegra_pcie_c8_dt g_dt;

static int op_dt_read(struct tegra_pcie_c8_dt *dt)
{
    if (g_dt_rc == 1) {
        g_dt_rc = tegra_pcie_c8_dt_parse(dtb_get_blob(), &g_dt);
    }
    *dt = g_dt;
    return g_dt_rc;
}

/* Only pins of the AON controller's data window (mapped, always on). */
static bool gpio_base_ok(uintptr_t b)
{
    return b >= TEGRA234_GPIO_AON_BASE && b < TEGRA234_GPIO_AON_BASE + 0x1000u &&
           (b & 0x1Fu) == 0;
}

static int op_gpio_read(uintptr_t b, struct tegra_pcie_c8_gpio_state *st)
{
    if (!gpio_base_ok(b) || st == NULL) {
        return -1;
    }
    st->enable_config = mmio_rd32(b + GPIO_ENABLE_CONFIG);
    st->input = mmio_rd32(b + GPIO_INPUT);
    st->output_control = mmio_rd32(b + GPIO_OUTPUT_CONTROL);
    st->output_value = mmio_rd32(b + GPIO_OUTPUT_VALUE);
    st->valid = true;
    return 0;
}

static int op_gpio_drive(uintptr_t b, bool high)
{
    if (!gpio_base_ok(b)) {
        return -1;
    }
    /* gpio-tegra186 order: value, drive enable, then direction. */
    mmio_wr32(b + GPIO_OUTPUT_VALUE, high ? 1u : 0u);
    mmio_wr32(b + GPIO_OUTPUT_CONTROL, mmio_rd32(b + GPIO_OUTPUT_CONTROL) & ~1u);
    mmio_wr32(b + GPIO_ENABLE_CONFIG, mmio_rd32(b + GPIO_ENABLE_CONFIG) | 3u);
    return 0;
}

static void op_udelay(uint32_t us) { timer_busy_wait_us(us); }
static uint64_t op_counter(void) { return timer_get_count(); }
static uint64_t op_counter_hz(void) { return timer_get_frequency(); }
static uint64_t op_now_us(void)
{
    uint64_t f = timer_get_frequency();
    uint64_t c = timer_get_count();
    return f != 0 ? (c / f) * 1000000u + ((c % f) * 1000000u) / f : 0;
}

/* iMSI-RX target: the dedicated, page-aligned 4 KiB page in the kernel
 * image (tegra_pcie_c8_msi_page, pcie_tegra234_c8_cold.c). Kernel
 * PA == VA on Jetson. */
static uint32_t op_msi_target(void)
{
    return (uint32_t)(uintptr_t)tegra_pcie_c8_msi_page();
}

static void c8_msi_isr(void)
{
    /* Powered bracket around the DBI status access (slmos-review W1,
     * #25); the dispatched handlers take their own access bracket. */
    if (!tegra_pcie_c8_powered_begin()) {
        return;
    }
    uint32_t st = mmio_rd32(C8_DBI_MSI_STATUS);
    if (st != 0) {
        mmio_wr32(C8_DBI_MSI_STATUS, st);
    }
    tegra_pcie_c8_access_end();
    if (st != 0) {
        tegra_pcie_c8_msi_dispatch(st);
    }
}

static int g_irq_attached;
static int g_intr_attached;

static void c8_intr_isr(void)
{
    tegra_pcie_c8_intr_dispatch();
}

static int op_intr_attach(void)
{
    if (__atomic_load_n(&g_intr_attached, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    if (gic_register_handler(C8_INTR_INTID, c8_intr_isr) < 0) {
        return -1;
    }
    gic_enable_irq(C8_INTR_INTID);
    __atomic_store_n(&g_intr_attached, 1, __ATOMIC_RELEASE);
    return 0;
}

static void op_intr_disable(void)
{
    gic_disable_irq(C8_INTR_INTID);
}

static int op_irq_attach(void)
{
    if (__atomic_load_n(&g_irq_attached, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    if (gic_register_handler(C8_MSI_INTID, c8_msi_isr) < 0) {
        return -1;
    }
    gic_enable_irq(C8_MSI_INTID);
    __atomic_store_n(&g_irq_attached, 1, __ATOMIC_RELEASE);
    return 0;
}

const struct tegra_pcie_c8_ops tegra_pcie_c8_real_ops = {
    .bpmp_ready = op_bpmp_ready,
    .pg_set = op_pg_set,
    .pg_get = op_pg_get,
    .uphy_set = op_uphy_set,
    .clk_set = op_clk_set,
    .clk_is_enabled = op_clk_is_enabled,
    .clk_set_rate = op_clk_set_rate,
    .rst_apb = op_rst_apb,
    .rst_core = op_rst_core,
    .dt_read = op_dt_read,
    .gpio_drive = op_gpio_drive,
    .gpio_read = op_gpio_read,
    .rd32 = op_rd32, .wr32 = op_wr32,
    .rd16 = op_rd16, .wr16 = op_wr16,
    .rd8 = op_rd8, .wr8 = op_wr8,
    .udelay = op_udelay,
    .now_us = op_now_us,
    .counter = op_counter,
    .counter_hz = op_counter_hz,
    .irq_attach = op_irq_attach,
    .intr_attach = op_intr_attach,
    .intr_disable = op_intr_disable,
    .msi_target = op_msi_target,
};

#else /* !PLATFORM_JETSON_ORIN_NANO: every hook refuses */

static bool st_bpmp_ready(void) { return false; }
static int st_bool(bool on) { (void)on; return -1; }
static int st_intp(int *p) { (void)p; return -1; }
static int st_rate(uint64_t hz, uint64_t *got) { (void)hz; (void)got; return -1; }
static int st_dt(struct tegra_pcie_c8_dt *dt) { (void)dt; return -1; }
static int st_gdrive(uintptr_t b, bool h) { (void)b; (void)h; return -1; }
static int st_gread(uintptr_t b, struct tegra_pcie_c8_gpio_state *s) { (void)b; (void)s; return -1; }
static uint32_t st_rd32(uintptr_t a) { (void)a; return 0xFFFFFFFFu; }
static void st_wr32(uintptr_t a, uint32_t v) { (void)a; (void)v; }
static uint16_t st_rd16(uintptr_t a) { (void)a; return 0xFFFFu; }
static void st_wr16(uintptr_t a, uint16_t v) { (void)a; (void)v; }
static uint8_t st_rd8(uintptr_t a) { (void)a; return 0xFFu; }
static void st_wr8(uintptr_t a, uint8_t v) { (void)a; (void)v; }
static void st_udelay(uint32_t us) { (void)us; }
static uint64_t st_zero(void) { return 0; }
static int st_irq(void) { return -1; }
static void st_void(void) { }
static uint32_t st_msi(void) { return 0; }

const struct tegra_pcie_c8_ops tegra_pcie_c8_real_ops = {
    .bpmp_ready = st_bpmp_ready,
    .pg_set = st_bool, .pg_get = st_intp, .uphy_set = st_bool,
    .clk_set = st_bool, .clk_is_enabled = st_intp, .clk_set_rate = st_rate,
    .rst_apb = st_bool, .rst_core = st_bool,
    .dt_read = st_dt, .gpio_drive = st_gdrive, .gpio_read = st_gread,
    .rd32 = st_rd32, .wr32 = st_wr32, .rd16 = st_rd16, .wr16 = st_wr16,
    .rd8 = st_rd8, .wr8 = st_wr8,
    .udelay = st_udelay, .now_us = st_zero, .counter = st_zero, .counter_hz = st_zero,
    .irq_attach = st_irq, .intr_attach = st_irq, .intr_disable = st_void,
    .msi_target = st_msi,
};

#endif /* PLATFORM_JETSON_ORIN_NANO */
